/** @file metrics.cpp The registry the process builds: the Prometheus counters, gauges and histograms `ITelemetry`
    increments, HealthState's collector, the readiness answer, and the server that serves them. What a domain reports
    is metrics_report.cpp's. */

#include "telemetry/metrics.hpp"

#include "telemetry/logger.hpp"

#include "metrics_impl.hpp"
#include "metrics_labels.hpp"
#include "metrics_server.hpp"

#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/metric_family.h>
#include <prometheus/registry.h>
#include <prometheus/text_serializer.h>

#include <array>
#include <exception>
#include <fmt/core.h>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::telemetry {

std::vector<prometheus::MetricFamily> HealthCollectable::Collect() const {
    std::vector<prometheus::MetricFamily> families;
    const auto gauge = [&](const char* name, const char* help, double value) {
        prometheus::MetricFamily family;
        family.name = name;
        family.help = help;
        family.type = prometheus::MetricType::Gauge;
        family.metric.emplace_back();
        family.metric.back().gauge.value = value;
        families.push_back(std::move(family));
    };
    gauge("tg_health_authorized", "1 when the Telegram session is authorized, else 0", state_.authorized() ? 1.0 : 0.0);
    gauge("tg_health_connected", "1 when the transport can reach Telegram, else 0 (authorized alone is not enough)",
          state_.connected() ? 1.0 : 0.0);
    gauge("tg_health_uptime_seconds", "Seconds since process start", state_.uptime_seconds());
    gauge("tg_health_last_received_timestamp_seconds", "Unix time of the last accepted message, 0 = never",
          static_cast<double>(state_.last_received()));
    gauge("tg_health_last_sent_timestamp_seconds", "Unix time of the last delivered message, 0 = never",
          static_cast<double>(state_.last_sent()));
    gauge("llm_health_last_ok_timestamp_seconds",
          "Unix time of the last successful completion, 0 = never; /ready waits on it, the container health check "
          "does not",
          static_cast<double>(state_.last_llm_ok()));
    return families;
}

ReadinessAnswer readiness_answer(const HealthState& health) {
    /* Every unmet condition, not the first: a bot that is logged out and whose model is down is one report, and an
       operator reading it sees both. The lines are fixed text, so nothing of a client's reaches the page. */
    std::string unmet;
    const auto fail = [&unmet](std::string_view line) {
        unmet += line;
        unmet += '\n';
    };
    if (!health.authorized()) fail("telegram: the session is not authorized");
    if (!health.connected()) fail("telegram: the transport is not connected");
    if (!health.migrations_complete()) fail("storage: the schema is not migrated to this build");
    if (health.last_llm_ok() == 0) fail("model: no completion has succeeded since the start");
    if (unmet.empty()) return ReadinessAnswer{200, "ready\n"};
    return ReadinessAnswer{503, "not ready\n" + unmet};
}

std::expected<std::unique_ptr<Telemetry>, core::Error> Telemetry::create(std::string_view bind) {
    auto impl = std::make_unique<Impl>();

    auto& received = prometheus::BuildCounter()
                         .Name("tg_messages_received_total")
                         .Help("Incoming messages by outcome")
                         .Register(*impl->registry);
    for (const auto status : kReceiveStatuses) {
        impl->received.at(static_cast<std::size_t>(status)) = &received.Add({{"status", label(status)}});
    }
    auto& sent = prometheus::BuildCounter()
                     .Name("tg_messages_sent_total")
                     .Help("Outgoing messages by outcome")
                     .Register(*impl->registry);
    for (const auto status : kSendStatuses) {
        impl->sent.at(static_cast<std::size_t>(status)) = &sent.Add({{"status", label(status)}});
    }
    /* The media the filter saw, by kind and outcome: a drop is one of RULE-CHAT-13's or RULE-CHAT-14's reasons, whose
       Debug line names it, so this family answers "how much media arrived, and how much of it was answered" without
       ever a file id. */
    auto& media = prometheus::BuildCounter()
                      .Name("media_received_total")
                      .Help("Messages carrying media by kind and outcome: accepted (answered) or dropped (filtered)")
                      .Register(*impl->registry);
    for (const auto kind : kMediaKinds) {
        for (const auto status : kMediaStatuses) {
            impl->media_received.at(static_cast<std::size_t>(kind)).at(static_cast<std::size_t>(status)) =
                &media.Add({{"kind", label(kind)}, {"status", label(status)}});
        }
    }
    /* The hearing path's own two: a dropped note makes no reply, so this counter is the only way an unavailable or a
       slow speech service is noticed at all. A cache hit moves neither series. */
    auto& transcriptions = prometheus::BuildCounter()
                               .Name("transcription_requests_total")
                               .Help("Speech-service transcriptions by outcome; a cache hit is no request")
                               .Register(*impl->registry);
    for (const auto status : kTranscriptionStatuses) {
        impl->transcriptions.at(static_cast<std::size_t>(status)) = &transcriptions.Add({{"status", label(status)}});
    }
    impl->transcription_latency =
        &prometheus::BuildHistogram()
             .Name("transcription_latency_seconds")
             .Help("Time of one transcription, the adapter's retry included and a cache hit excluded")
             .Register(*impl->registry)
             .Add({}, std::vector<double>(kTranscriptionBuckets.begin(), kTranscriptionBuckets.end()));
    /* The seeing path's pair: a description that fails leaves the image unanswered, and a slow one delays the reply,
       so both are how the model server's vision projector is noticed at all. */
    auto& vision = prometheus::BuildCounter()
                       .Name("vision_requests_total")
                       .Help("Image descriptions by outcome; a cache hit is no request")
                       .Register(*impl->registry);
    for (const auto status : kVisionStatuses) {
        impl->vision.at(static_cast<std::size_t>(status)) = &vision.Add({{"status", label(status)}});
    }
    impl->vision_latency =
        &prometheus::BuildHistogram()
             .Name("vision_latency_seconds")
             .Help("Time of one image description, the adapter's retry included and a cache hit excluded")
             .Register(*impl->registry)
             .Add({}, std::vector<double>(kVisionBuckets.begin(), kVisionBuckets.end()));
    /* The speech path's pair: a synthesis that fails leaves no voice note, and a slow one is the wait the husband
       sees, so both are how the Piper service is noticed at all. */
    auto& tts =
        prometheus::BuildCounter()
            .Name("tts_requests_total")
            .Help("Speech syntheses by outcome; a request refused before any connection and a cache hit are no request")
            .Register(*impl->registry);
    for (const auto status : kTtsStatuses) {
        impl->tts.at(static_cast<std::size_t>(status)) = &tts.Add({{"status", label(status)}});
    }
    impl->tts_latency =
        &prometheus::BuildHistogram()
             .Name("tts_latency_seconds")
             .Help("Time of one synthesis, connection, speech and encoding included, and a cache hit excluded")
             .Register(*impl->registry)
             .Add({}, std::vector<double>(kTtsBuckets.begin(), kTtsBuckets.end()));
    /* The speech cache's pair: the notes answered without a synthesis, and how much is kept on disk for that. */
    impl->tts_cache_hits = &prometheus::BuildCounter()
                                .Name("tts_cache_hits_total")
                                .Help("Voice notes answered from the speech cache; a hit is no synthesis request")
                                .Register(*impl->registry)
                                .Add({});
    impl->tts_cache_bytes = &prometheus::BuildGauge()
                                 .Name("tts_cache_bytes")
                                 .Help("Bytes of voice notes the speech cache holds on disk")
                                 .Register(*impl->registry)
                                 .Add({});
    impl->processing = &prometheus::BuildHistogram()
                            .Name("tg_message_processing_seconds")
                            .Help("Brain handling time: message received to reply published")
                            .Register(*impl->registry)
                            .Add({}, std::vector<double>(kProcessingBuckets.begin(), kProcessingBuckets.end()));
    auto& llm = prometheus::BuildCounter()
                    .Name("llm_requests_total")
                    .Help("Completions by outcome; the client's retries are one request")
                    .Register(*impl->registry);
    for (const auto status : kLlmStatuses) {
        impl->llm.at(static_cast<std::size_t>(status)) = &llm.Add({{"status", label(status)}});
    }
    impl->llm_providers = &prometheus::BuildCounter()
                               .Name("llm_provider_requests_total")
                               .Help("One ordered provider's outcome per chat or embedding call")
                               .Register(*impl->registry);
    impl->llm_generation = &prometheus::BuildHistogram()
                                .Name("llm_generation_latency_seconds")
                                .Help("Time of one completion, the client's retries included")
                                .Register(*impl->registry)
                                .Add({}, std::vector<double>(kGenerationBuckets.begin(), kGenerationBuckets.end()));
    /* A streamed reply's two: how long the husband waits before its first text appears, and how many streams failed —
       the latter counted once whatever code the failure carried. */
    impl->llm_first_token =
        &prometheus::BuildHistogram()
             .Name("llm_first_token_seconds")
             .Help("Time from the start of a streamed completion to its first text; a stream with no text reports none")
             .Register(*impl->registry)
             .Add({}, std::vector<double>(kFirstTokenBuckets.begin(), kFirstTokenBuckets.end()));
    impl->reply_stream_failures =
        &prometheus::BuildCounter()
             .Name("reply_stream_failures_total")
             .Help("Streamed replies that failed: a deadline, a broken stream or a refused answer")
             .Register(*impl->registry)
             .Add({});
    /* What the chunked delivery published: the pieces of the reply, the fallbacks and the deliveries shutdown
     * ended, so a dashboard says how many replies arrive as several messages and how often a stream fails. */
    auto& reply_chunks = prometheus::BuildCounter()
                             .Name("reply_chunks_total")
                             .Help("Messages the chunked delivery of a reply published: ok (a piece of the "
                                   "reply), fallback or cancelled (once per turn)")
                             .Register(*impl->registry);
    for (const auto status : kReplyStatuses) {
        impl->reply_chunks.at(static_cast<std::size_t>(status)) = &reply_chunks.Add({{"status", label(status)}});
    }
    impl->llm_tool_rounds = &prometheus::BuildHistogram()
                                 .Name("llm_tool_rounds")
                                 .Help("Generations one message's tool loop made: 1 is a plain reply")
                                 .Register(*impl->registry)
                                 .Add({}, std::vector<double>(kToolRoundBuckets.begin(), kToolRoundBuckets.end()));
    impl->waiting_chats = &prometheus::BuildGauge()
                               .Name("brain_waiting_chats")
                               .Help("Chats waiting for Brain's one attention lane")
                               .Register(*impl->registry)
                               .Add({});
    auto& brain_dropped = prometheus::BuildCounter()
                              .Name("brain_messages_dropped_total")
                              .Help("Messages the brain runner dropped, by the bound that refused them")
                              .Register(*impl->registry);
    for (const auto reason : kBrainDropReasons) {
        impl->brain_dropped.at(static_cast<std::size_t>(reason)) = &brain_dropped.Add({{"reason", label(reason)}});
    }
    const auto memory_counter = [&](const char* name, const char* help) {
        auto& family = prometheus::BuildCounter().Name(name).Help(help).Register(*impl->registry);
        std::array<prometheus::Counter*, kMemoryStatuses.size()> counters{};
        for (const auto status : kMemoryStatuses) {
            counters.at(static_cast<std::size_t>(status)) = &family.Add({{"status", label(status)}});
        }
        return counters;
    };
    impl->memory_saved = memory_counter("memory_save_total", "Conversation-store writes by outcome");
    impl->memory_read = memory_counter("memory_read_total", "Conversation-store reads by outcome");
    impl->memory_deleted = memory_counter("memory_delete_total", "Conversation-store retention deletes by outcome");
    auto& sqlite_errors = prometheus::BuildCounter()
                              .Name("sqlite_errors_total")
                              .Help("SQLite refusals, by what they were: busy, schema or query")
                              .Register(*impl->registry);
    for (const auto kind : kSqliteErrorKinds) {
        impl->sqlite_errors.at(static_cast<std::size_t>(kind)) = &sqlite_errors.Add({{"kind", label(kind)}});
    }
    auto& embeddings = prometheus::BuildCounter()
                           .Name("embedding_requests_total")
                           .Help("Embedding calls by outcome: ok, error or a configured-dimension mismatch")
                           .Register(*impl->registry);
    for (const auto status : kEmbeddingStatuses) {
        impl->embeddings.at(static_cast<std::size_t>(status)) = &embeddings.Add({{"status", label(status)}});
    }
    impl->memory_search = &prometheus::BuildHistogram()
                               .Name("memory_search_latency_seconds")
                               .Help("Time of one semantic search over the bounded candidate window")
                               .Register(*impl->registry)
                               .Add({}, std::vector<double>(kSearchBuckets.begin(), kSearchBuckets.end()));
    impl->memory_search_hits = &prometheus::BuildHistogram()
                                    .Name("memory_search_hits")
                                    .Help("Hits one successful semantic search returned; a failed search reports none")
                                    .Register(*impl->registry)
                                    .Add({}, std::vector<double>(kSearchHitBuckets.begin(), kSearchHitBuckets.end()));
    auto& recall_gates = prometheus::BuildCounter()
                             .Name("recall_gate_total")
                             .Help("Recall gate decisions by outcome: searched or skipped")
                             .Register(*impl->registry);
    for (const auto status : kRecallGateStatuses) {
        impl->recall_gates.at(static_cast<std::size_t>(status)) = &recall_gates.Add({{"status", label(status)}});
    }
    auto& query_rewrites = prometheus::BuildCounter()
                               .Name("query_rewrite_total")
                               .Help("Recall query rewrites by outcome: ok, fallback or skipped")
                               .Register(*impl->registry);
    for (const auto status : kQueryRewriteStatuses) {
        impl->query_rewrites.at(static_cast<std::size_t>(status)) = &query_rewrites.Add({{"status", label(status)}});
    }
    impl->memory_search_top_score =
        &prometheus::BuildHistogram()
             .Name("memory_search_top_score")
             .Help("Best cosine similarity one successful recall search returned; no hits report none")
             .Register(*impl->registry)
             .Add({}, std::vector<double>(kSearchScoreBuckets.begin(), kSearchScoreBuckets.end()));
    impl->facts_written = &prometheus::BuildCounter()
                               .Name("facts_written_total")
                               .Help("Facts the extraction stored, one increment per written fact")
                               .Register(*impl->registry)
                               .Add({});
    impl->facts_rejected = &prometheus::BuildCounter()
                                .Name("facts_rejected_total")
                                .Help("Extractions that stored nothing: a failed call or an answer the schema refused")
                                .Register(*impl->registry)
                                .Add({});
    impl->facts_used = &prometheus::BuildCounter()
                            .Name("facts_used_total")
                            .Help("Facts a reply prompt carried, one increment per fact in its section")
                            .Register(*impl->registry)
                            .Add({});
    auto& import_records = prometheus::BuildCounter()
                               .Name("history_import_records_total")
                               .Help("History-import records by outcome: imported, skipped or quarantined")
                               .Register(*impl->registry);
    for (const auto status : kHistoryImportStatuses) {
        impl->import_records.at(static_cast<std::size_t>(status)) = &import_records.Add({{"status", label(status)}});
    }
    impl->import_batches = &prometheus::BuildCounter()
                                .Name("history_import_batches_total")
                                .Help("History-import batches committed, one transaction and its cursor each")
                                .Register(*impl->registry)
                                .Add({});
    /* The label is the approved profile's version, 0 being the fallback persona: a small integer, not an id, and a
       series appears only for a version a reply was actually built on. */
    impl->personality_loads = &prometheus::BuildCounter()
                                   .Name("personality_profile_load_total")
                                   .Help("Reply prompts by the personality profile version they were built on; "
                                         "0 is the fallback llm.system_prompt")
                                   .Register(*impl->registry);
    impl->personality_redactions = &prometheus::BuildCounter()
                                        .Name("personality_redaction_total")
                                        .Help("Items the personality redactor removed before they reached the prompt")
                                        .Register(*impl->registry)
                                        .Add({});
    /* What the reply path holds, not what was approved at some point: the version is 0 while no profile is loaded,
       and the approval instant is the row's own, so a dashboard can say "v3, approved 2 h ago". */
    impl->personality_version = &prometheus::BuildGauge()
                                     .Name("personality_version")
                                     .Help("Approved personality profile the reply path holds; 0 is the fallback "
                                           "llm.system_prompt")
                                     .Register(*impl->registry)
                                     .Add({});
    impl->personality_examples = &prometheus::BuildGauge()
                                      .Name("personality_examples")
                                      .Help("Style examples the loaded profile carries")
                                      .Register(*impl->registry)
                                      .Add({});
    impl->personality_approved = &prometheus::BuildGauge()
                                      .Name("personality_approved_timestamp_seconds")
                                      .Help("Unix time the loaded profile was approved, 0 = no profile")
                                      .Register(*impl->registry)
                                      .Add({});
    /* The editor's reload: one increment per attempt, labelled by what it applied, so a file that keeps failing
       validation is visible on a dashboard rather than only in the log. */
    auto& reloads = prometheus::BuildCounter()
                        .Name("config_reload_total")
                        .Help("Configuration reload attempts by outcome: applied, restart_only, unchanged or invalid")
                        .Register(*impl->registry);
    for (const auto result : kReloadResults) {
        impl->reloads.at(static_cast<std::size_t>(result)) = &reloads.Add({{"result", label(result)}});
    }
    /* The watch behind it: `ready` is 1 only while one runs, so a mount or a host without a working watch is a
       visible 0 rather than an absence a dashboard cannot tell from a quiet file. */
    impl->config_watch_ready = &prometheus::BuildGauge()
                                    .Name("config_watch_ready")
                                    .Help("1 while the configuration file is watched, else 0 — without a watch every "
                                          "setting is restart-only")
                                    .Register(*impl->registry)
                                    .Add({});
    impl->config_watch_changes = &prometheus::BuildCounter()
                                      .Name("config_watch_changes_total")
                                      .Help("Changes of the configuration file the watch reported since the process "
                                            "started")
                                      .Register(*impl->registry)
                                      .Add({});
    impl->config_watch_last_change = &prometheus::BuildGauge()
                                          .Name("config_watch_last_change_timestamp_seconds")
                                          .Help("Unix time of the last change the configuration watch reported, "
                                                "0 = none yet")
                                          .Register(*impl->registry)
                                          .Add({});
    /* Mood's two: the transition by the label it left (the three components stay off the metric set; `error` is a
       proposal that never reached the engine), and how often a chat's state was read. */
    auto& mood_updates = prometheus::BuildCounter()
                             .Name("mood_updates_total")
                             .Help("Mood updates applied, by the label they left: sad, neutral or happy, and error "
                                   "for a proposal that was refused")
                             .Register(*impl->registry);
    for (const auto mood : kMoodLabels) {
        impl->mood_updates.at(static_cast<std::size_t>(mood)) = &mood_updates.Add({{"label", label(mood)}});
    }
    impl->mood_loads = &prometheus::BuildCounter()
                            .Name("mood_state_load_total")
                            .Help("Reads of a chat's mood state, the load inside an update included")
                            .Register(*impl->registry)
                            .Add({});
    /* Why the mood did or did not move: the transition is above, this is the proposal that asked for it. */
    auto& mood_proposals = prometheus::BuildCounter()
                               .Name("mood_proposals_total")
                               .Help("Mood proposals by what became of them: applied, unanswered, invalid, unstored "
                                     "or cancelled")
                               .Register(*impl->registry);
    for (const auto outcome : kMoodProposals) {
        impl->mood_proposals.at(static_cast<std::size_t>(outcome)) = &mood_proposals.Add({{"outcome", label(outcome)}});
    }
    /* The state itself, which the transition counters cannot answer: its three components and the band it is in, one
       1/0 series per band so a dashboard names the current mood without re-deriving the bands its own way. The bot
       serves one conversation, so these carry no chat label; a chat's state never becomes one. */
    const auto mood_gauge = [&](const char* name, const char* help, double initial) {
        auto* gauge = &prometheus::BuildGauge().Name(name).Help(help).Register(*impl->registry).Add({});
        gauge->Set(initial);
        return gauge;
    };
    impl->mood_valence =
        mood_gauge("mood_valence", "Valence of the state the last reply loaded or updated, -1..1", 0.0);
    impl->mood_arousal = mood_gauge("mood_arousal", "Arousal of the state the last reply loaded or updated, 0..1", 0.5);
    impl->mood_energy = mood_gauge("mood_energy", "Energy of the state the last reply loaded or updated, 0..1", 0.5);
    auto& mood_bands = prometheus::BuildGauge()
                           .Name("mood_label")
                           .Help("The current mood band as a 1/0 series: sad, neutral or happy")
                           .Register(*impl->registry);
    for (const auto band : kMoodBands) {
        auto* gauge = &mood_bands.Add({{"mood", label(band)}});
        /* The baseline is the state a chat with no row gets, and the band the process starts in. */
        gauge->Set(band == core::MoodLabel::neutral ? 1.0 : 0.0);
        impl->mood_bands.at(static_cast<std::size_t>(band)) = gauge;
    }
    /* A contact's standing: the transition by the label it left, and why the proposal that asked for it did or did not
       become one. No chat label: the bot serves one conversation per series, and a contact's id is never a label. */
    auto& attitude_updates = prometheus::BuildCounter()
                                 .Name("attitude_updates_total")
                                 .Help("Contact-attitude updates applied, by the label they left: stranger, neutral, "
                                       "friendly, close or hostile")
                                 .Register(*impl->registry);
    for (const auto standing : kAttitudeLabels) {
        impl->attitude_updates.at(static_cast<std::size_t>(standing)) =
            &attitude_updates.Add({{"label", label(standing)}});
    }
    auto& attitude_proposals = prometheus::BuildCounter()
                                   .Name("attitude_proposals_total")
                                   .Help("Attitude proposals by what became of them: applied, unanswered, invalid, "
                                         "unstored or cancelled")
                                   .Register(*impl->registry);
    for (const auto outcome : kAttitudeProposals) {
        impl->attitude_proposals.at(static_cast<std::size_t>(outcome)) =
            &attitude_proposals.Add({{"outcome", label(outcome)}});
    }
    /* Initiative's three: every tenth of a minute the engine asks the policy, a suppressed occurrence is counted by
       the bound or gate that stopped it, and a sent one is the message that went out — attempts minus sent minus
       suppressed is what a bound refused or a shutdown cancelled. */
    impl->proactive_attempts = &prometheus::BuildCounter()
                                    .Name("proactive_attempts_total")
                                    .Help("Proactive ticks that asked the policy, whatever the answer")
                                    .Register(*impl->registry)
                                    .Add({});
    impl->proactive_sent = &prometheus::BuildCounter()
                                .Name("proactive_sent_total")
                                .Help("Proactive messages a turn published")
                                .Register(*impl->registry)
                                .Add({});
    auto& proactive_suppressed =
        prometheus::BuildCounter()
            .Name("proactive_suppressed_total")
            .Help("Proactive messages not written, by the first bound or gate that stopped them: disabled, "
                  "quiet_hours, cooldown, daily_budget, activity, duplicate or resource")
            .Register(*impl->registry);
    for (const auto reason : kProactiveSuppressions) {
        impl->proactive_suppressed.at(static_cast<std::size_t>(reason)) =
            &proactive_suppressed.Add({{"reason", label(reason)}});
    }
    /* Presence: one series per state the engine answered, so a run says how much of it was night, how much was an
       idle chat and how much a conversation. */
    auto& activity_states = prometheus::BuildCounter()
                                .Name("activity_state_total")
                                .Help("Answers of the activity engine, by the state it answered: sleeping, idle or "
                                      "chatting")
                                .Register(*impl->registry);
    for (const auto state : kActivityStates) {
        impl->activity_states.at(static_cast<std::size_t>(state)) = &activity_states.Add({{"state", label(state)}});
    }
    /* The queue's two: every stored turn by what became of it, and how many wait. A scheduled turn is one per row — a
       sleeping burst of three is three — so scheduled minus resumed, superseded and expired is what the gauge holds. */
    auto& deferred = prometheus::BuildCounter()
                         .Name("turn_deferred_total")
                         .Help("Stored deferred turns by outcome: scheduled, resumed, superseded, expired or failed")
                         .Register(*impl->registry);
    for (const auto status : kDeferredStatuses) {
        impl->deferred.at(static_cast<std::size_t>(status)) = &deferred.Add({{"status", label(status)}});
    }
    impl->deferred_pending = &prometheus::BuildGauge()
                                  .Name("deferred_turns_pending")
                                  .Help("Messages waiting in the deferred queue after a schedule tick read it")
                                  .Register(*impl->registry)
                                  .Add({});

    build_tool_families(*impl);
    build_management_families(*impl);
    build_image_families(*impl);
    build_web_families(*impl);
    build_rerank_families(*impl);
    build_mcp_families(*impl);
    build_release_families(*impl);

    try {
        /* Declared last in Impl and stopped first there: the server's threads read the registry and the health
           state, so it goes before either. A bind it cannot take throws from here. */
        impl->server = std::make_unique<MetricsServer>(*impl->registry, *impl->health_collectable, impl->health, bind);
    } catch (const std::exception& e) {
        core::Error err(core::ErrorCode::config_invalid, fmt::format("metrics_bind '{}' unusable: {}", bind, e.what()));
        Critical("telemetry: {}", err.message);
        return std::unexpected(std::move(err));
    }
    Info("telemetry: serving /metrics, /health and /ready on {}", bind);
    return std::unique_ptr<Telemetry>(new Telemetry(std::move(impl)));
}

Telemetry::Telemetry(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
Telemetry::~Telemetry() = default;

} // namespace aw::smlq_sfw::telemetry
