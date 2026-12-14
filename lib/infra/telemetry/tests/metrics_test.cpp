/** @file metrics_test.cpp The metrics contract on its own: every counter, histogram and health gauge exists at
    zero before any traffic, an event moves exactly its series, no label carries a chat or user id, a connection
    that is down reads as unhealthy whatever the authorization says, and an unusable bind address is
    config_invalid. The media family and its two clients' pairs are metrics_media_test.cpp's. */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("telemetry: health state tracks auth and message times", "[telemetry][health]") {
    tel::HealthState health;
    REQUIRE_FALSE(health.authorized());
    REQUIRE(health.last_received() == 0);
    REQUIRE(health.last_sent() == 0);

    health.set_authorized(true);
    health.stamp_received();
    REQUIRE(health.authorized());
    REQUIRE(health.last_received() > 0);
    REQUIRE(health.last_sent() == 0);
}

TEST_CASE("telemetry: metrics expose bounded status labels and health gauges", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    SECTION("series exist at zero before any traffic, health starts unauthorized") {
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(tg_messages_received_total{status="accepted"} 0)"));
        REQUIRE(has(text, R"(tg_messages_received_total{status="filtered"} 0)"));
        REQUIRE(has(text, R"(tg_messages_sent_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(tg_messages_sent_total{status="error"} 0)"));
        REQUIRE(has(text, R"(tg_messages_sent_total{status="dropped"} 0)"));
        REQUIRE(has(text, "tg_health_authorized 0\n"));
        REQUIRE(has(text, "tg_health_connected 0\n"));
        REQUIRE(has(text, "tg_health_last_received_timestamp_seconds 0\n"));
        REQUIRE(has(text, R"(llm_requests_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(llm_requests_total{status="invalid_response"} 0)"));
        REQUIRE(has(text, "llm_generation_latency_seconds_count 0\n"));
        /* A streamed reply's two exist before anything streams. */
        REQUIRE(has(text, "llm_first_token_seconds_count 0\n"));
        REQUIRE(has(text, "reply_stream_failures_total 0\n"));
        REQUIRE(has(text, R"(reply_chunks_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(reply_chunks_total{status="fallback"} 0)"));
        REQUIRE(has(text, R"(reply_chunks_total{status="cancelled"} 0)"));
        REQUIRE(has(text, "llm_health_last_ok_timestamp_seconds 0\n"));
        REQUIRE(has(text, "brain_waiting_chats 0\n"));
        REQUIRE(has(text, R"(brain_messages_dropped_total{reason="lane_full"} 0)"));
        REQUIRE(has(text, R"(brain_messages_dropped_total{reason="inflight"} 0)"));
        REQUIRE(has(text, R"(memory_save_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(memory_save_total{status="error"} 0)"));
        REQUIRE(has(text, R"(memory_read_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(memory_delete_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(sqlite_errors_total{kind="busy"} 0)"));
        REQUIRE(has(text, R"(sqlite_errors_total{kind="schema"} 0)"));
        REQUIRE(has(text, R"(sqlite_errors_total{kind="query"} 0)"));
        REQUIRE(has(text, R"(embedding_requests_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(embedding_requests_total{status="error"} 0)"));
        REQUIRE(has(text, R"(embedding_requests_total{status="dimension_mismatch"} 0)"));
        REQUIRE(has(text, "memory_search_latency_seconds_count 0"));
        REQUIRE(has(text, "memory_search_hits_count 0"));
        REQUIRE(has(text, "facts_written_total 0\n"));
        REQUIRE(has(text, "facts_rejected_total 0\n"));
        REQUIRE(has(text, "facts_used_total 0\n"));
        REQUIRE(has(text, R"(history_import_records_total{status="imported"} 0)"));
        REQUIRE(has(text, R"(history_import_records_total{status="skipped"} 0)"));
        REQUIRE(has(text, R"(history_import_records_total{status="quarantined"} 0)"));
        REQUIRE(has(text, "history_import_batches_total 0\n"));
        /* The load counter has no series until a version was loaded, and redaction starts at zero. */
        REQUIRE(has(text, "personality_redaction_total 0\n"));
        REQUIRE_FALSE(has(text, "personality_profile_load_total"));
        REQUIRE(has(text, R"(config_reload_total{result="applied"} 0)"));
        REQUIRE(has(text, R"(config_reload_total{result="restart_only"} 0)"));
        REQUIRE(has(text, R"(config_reload_total{result="unchanged"} 0)"));
        REQUIRE(has(text, R"(config_reload_total{result="invalid"} 0)"));
        /* No watch and no profile before anything ran: the gauges name the state, not a hope. */
        REQUIRE(has(text, "config_watch_ready 0\n"));
        REQUIRE(has(text, "config_watch_changes_total 0\n"));
        REQUIRE(has(text, "config_watch_last_change_timestamp_seconds 0\n"));
        REQUIRE(has(text, "personality_version 0\n"));
        REQUIRE(has(text, "personality_examples 0\n"));
        REQUIRE(has(text, "personality_approved_timestamp_seconds 0\n"));
        /* Mood's transitions exist per band before any update, and the load counter is one series. */
        REQUIRE(has(text, R"(mood_updates_total{label="sad"} 0)"));
        REQUIRE(has(text, R"(mood_updates_total{label="neutral"} 0)"));
        REQUIRE(has(text, R"(mood_updates_total{label="happy"} 0)"));
        REQUIRE(has(text, R"(mood_updates_total{label="error"} 0)"));
        REQUIRE(has(text, "mood_state_load_total 0\n"));
        /* The state starts at the baseline a chat with no row is served, and the proposal that asks to move it has its
           series before the first reply. */
        REQUIRE(has(text, "mood_valence 0\n"));
        REQUIRE(has(text, "mood_arousal 0.5\n"));
        REQUIRE(has(text, "mood_energy 0.5\n"));
        REQUIRE(has(text, R"(mood_label{mood="sad"} 0)"));
        REQUIRE(has(text, R"(mood_label{mood="neutral"} 1)"));
        REQUIRE(has(text, R"(mood_label{mood="happy"} 0)"));
        REQUIRE(has(text, R"(mood_proposals_total{outcome="applied"} 0)"));
        REQUIRE(has(text, R"(mood_proposals_total{outcome="unanswered"} 0)"));
        REQUIRE(has(text, R"(mood_proposals_total{outcome="invalid"} 0)"));
        REQUIRE(has(text, R"(mood_proposals_total{outcome="unstored"} 0)"));
        REQUIRE(has(text, R"(mood_proposals_total{outcome="cancelled"} 0)"));
        /* Initiative's two: every tick asks, and each bound has its series before it refuses anything. */
        REQUIRE(has(text, "proactive_attempts_total 0\n"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="disabled"} 0)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="quiet_hours"} 0)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="cooldown"} 0)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="daily_budget"} 0)"));
        /* The tools' two: every tool of the build has its series before the first call, and an unregistered name is
           counted under `unknown` rather than a label the model wrote. */
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="list_chats"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="refused",tool="react_with_emoji"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="error",tool="unknown"} 0)"));
        REQUIRE(has(text, R"(tool_latency_seconds_count{status="",tool="search_messages"} 0)") == false);
        REQUIRE(has(text, R"(tool_latency_seconds_count{tool="search_messages"} 0)"));
        /* The retrieval metatool has its label too, and every ranking outcome has its series before the first
           lookup. */
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="find_tools"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="refused",tool="take_photo"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="error",tool="record_audio"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="mcp"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="empty"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="fallback"} 0)"));
        /* The scope guard's family has its series before the first refused call, under the registry's label. */
        REQUIRE(has(text, R"(tool_scope_refused_total{tool="search_messages"} 0)"));
        REQUIRE(has(text, R"(tool_scope_refused_total{tool="unknown"} 0)"));
    }

    SECTION("events move counters, histogram and health") {
        telemetry.set_authorized(true);
        telemetry.message_received(core::ReceiveStatus::accepted);
        telemetry.message_received(core::ReceiveStatus::filtered);
        telemetry.message_sent(core::SendStatus::ok);
        telemetry.message_sent(core::SendStatus::error);
        telemetry.observe_processing(std::chrono::milliseconds(20));
        telemetry.llm_request(core::LlmStatus::ok);
        telemetry.llm_request(core::LlmStatus::timeout);
        telemetry.observe_llm_generation(std::chrono::milliseconds(20));
        telemetry.observe_llm_first_token(std::chrono::milliseconds(20));
        telemetry.reply_stream_failure();
        telemetry.reply_chunk(core::ReplyStatus::ok);
        telemetry.reply_chunk(core::ReplyStatus::fallback);
        telemetry.reply_chunk(core::ReplyStatus::cancelled);

        const auto text = telemetry.render();
        REQUIRE(has(text, R"(tg_messages_received_total{status="accepted"} 1)"));
        REQUIRE(has(text, R"(tg_messages_received_total{status="filtered"} 1)"));
        REQUIRE(has(text, R"(tg_messages_sent_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(tg_messages_sent_total{status="error"} 1)"));
        REQUIRE(has(text, "tg_message_processing_seconds_count 1"));
        REQUIRE(has(text, R"(tg_message_processing_seconds_bucket{le="0.025"} 1)"));
        REQUIRE(has(text, "tg_health_authorized 1\n"));
        REQUIRE_FALSE(has(text, "tg_health_last_received_timestamp_seconds 0\n"));
        REQUIRE_FALSE(has(text, "tg_health_last_sent_timestamp_seconds 0\n"));
        REQUIRE(telemetry.health().authorized());
        REQUIRE(has(text, R"(llm_requests_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(llm_requests_total{status="timeout"} 1)"));
        REQUIRE(has(text, R"(llm_requests_total{status="unavailable"} 0)"));
        REQUIRE(has(text, "llm_generation_latency_seconds_count 1"));
        REQUIRE(has(text, R"(llm_generation_latency_seconds_bucket{le="0.05"} 1)"));
        /* The processing histogram spans the 45-second generation deadline, not the echo's milliseconds. */
        REQUIRE(has(text, R"(tg_message_processing_seconds_bucket{le="45"} 1)"));
        /* Pins the bounds docs/RUNTIME.md § Health endpoint states: "histogram to 60 s" for the processing path
           and "histogram to the 45 s deadline" for the generation. Change both, in one commit. */
        REQUIRE(has(text, R"(tg_message_processing_seconds_bucket{le="60"} 1)"));
        REQUIRE(has(text, R"(llm_generation_latency_seconds_bucket{le="45"} 1)"));
        REQUIRE_FALSE(has(text, "llm_health_last_ok_timestamp_seconds 0\n"));
        /* Pins the bound docs/RUNTIME.md § Health endpoint states: `llm_first_token_seconds` "to the 30 s one", the
           stream's first-chunk deadline. Change both, in one commit. */
        REQUIRE(has(text, "llm_first_token_seconds_count 1"));
        REQUIRE(has(text, R"(llm_first_token_seconds_bucket{le="0.05"} 1)"));
        REQUIRE(has(text, R"(llm_first_token_seconds_bucket{le="30"} 1)"));
        REQUIRE(has(text, "reply_stream_failures_total 1\n"));
        REQUIRE(has(text, R"(reply_chunks_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(reply_chunks_total{status="fallback"} 1)"));
        REQUIRE(has(text, R"(reply_chunks_total{status="cancelled"} 1)"));

        telemetry.set_authorized(false);
        REQUIRE(has(telemetry.render(), "tg_health_authorized 0\n"));
    }

    SECTION("only a successful generation stamps the last-ok time") {
        telemetry.llm_request(core::LlmStatus::rate_limited);
        REQUIRE(has(telemetry.render(), "llm_health_last_ok_timestamp_seconds 0\n"));
        telemetry.llm_request(core::LlmStatus::ok);
        REQUIRE_FALSE(has(telemetry.render(), "llm_health_last_ok_timestamp_seconds 0\n"));
    }

    SECTION("the transport reports connected only once it is ready") {
        REQUIRE(has(telemetry.render(), "tg_health_connected 0\n"));
        telemetry.set_connection_state(core::ConnectionState::connecting);
        REQUIRE(has(telemetry.render(), "tg_health_connected 0\n"));
        telemetry.set_connection_state(core::ConnectionState::ready);
        REQUIRE(has(telemetry.render(), "tg_health_connected 1\n"));
        telemetry.set_connection_state(core::ConnectionState::waiting);
        REQUIRE(has(telemetry.render(), "tg_health_connected 0\n"));
    }

    SECTION("the brain lane's gauge follows the queue and a drop moves its reason") {
        telemetry.set_waiting_chats(3);
        REQUIRE(has(telemetry.render(), "brain_waiting_chats 3\n"));
        telemetry.brain_message_dropped(core::BrainDropReason::lane_full);
        telemetry.brain_message_dropped(core::BrainDropReason::inflight);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(brain_messages_dropped_total{reason="lane_full"} 1)"));
        REQUIRE(has(text, R"(brain_messages_dropped_total{reason="inflight"} 1)"));
        telemetry.set_waiting_chats(0);
        REQUIRE(has(telemetry.render(), "brain_waiting_chats 0\n"));
    }

    /* The profile's series appear per approved version, 0 being the fallback persona: a reply on the fallback and one
       on version 3 are two series, and the redaction counter counts the items, not the passes. */
    SECTION("the personality counters follow the loaded version and the redaction") {
        telemetry.personality_profile_load(0);
        telemetry.personality_profile_load(3);
        telemetry.personality_profile_load(3);
        telemetry.personality_redaction(2);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(personality_profile_load_total{version="0"} 1)"));
        REQUIRE(has(text, R"(personality_profile_load_total{version="3"} 2)"));
        REQUIRE(has(text, "personality_redaction_total 2\n"));
    }

    SECTION("the conversation store's counters follow its own outcomes") {
        telemetry.memory_save(core::MemoryStatus::ok);
        telemetry.memory_save(core::MemoryStatus::error);
        telemetry.memory_read(core::MemoryStatus::ok);
        telemetry.memory_delete(core::MemoryStatus::error);
        telemetry.sqlite_error(core::SqliteErrorKind::busy);
        telemetry.sqlite_error(core::SqliteErrorKind::query);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(memory_save_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(memory_save_total{status="error"} 1)"));
        REQUIRE(has(text, R"(memory_read_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(memory_read_total{status="error"} 0)"));
        REQUIRE(has(text, R"(memory_delete_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(memory_delete_total{status="error"} 1)"));
        REQUIRE(has(text, R"(sqlite_errors_total{kind="busy"} 1)"));
        REQUIRE(has(text, R"(sqlite_errors_total{kind="schema"} 0)"));
        REQUIRE(has(text, R"(sqlite_errors_total{kind="query"} 1)"));
    }

    /* Recall reports one embedding per call with its own label, and one search's latency and hit count; a dimension
       mismatch is the one failure worth a series of its own, because it is fixed in config. */
    SECTION("the embedding and semantic-search metrics follow their calls") {
        telemetry.embedding_request(core::EmbeddingStatus::ok);
        telemetry.embedding_request(core::EmbeddingStatus::dimension_mismatch);
        telemetry.embedding_request(core::EmbeddingStatus::error);
        telemetry.observe_memory_search(std::chrono::microseconds(200));
        telemetry.memory_search_hits(3);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(embedding_requests_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(embedding_requests_total{status="dimension_mismatch"} 1)"));
        REQUIRE(has(text, R"(embedding_requests_total{status="error"} 1)"));
        REQUIRE(has(text, "memory_search_latency_seconds_count 1"));
        REQUIRE(has(text, R"(memory_search_latency_seconds_bucket{le="0.0005"} 1)"));
        /* The candidate window is 32 and the answer is at most 8: the distribution is bounded by design. */
        REQUIRE(has(text, "memory_search_hits_count 1"));
        REQUIRE(has(text, R"(memory_search_hits_bucket{le="8"} 1)"));
    }

    /* The facts' three counters carry no label: a fact exists or does not, a refused answer names itself in its Warn
       line rather than on /metrics, and a prompt reports how many facts it carried in one call. */
    SECTION("the fact counters follow their outcomes") {
        telemetry.facts_written();
        telemetry.facts_written();
        telemetry.facts_rejected();
        telemetry.facts_used(3);
        telemetry.facts_used(2);
        const auto text = telemetry.render();
        REQUIRE(has(text, "facts_written_total 2\n"));
        REQUIRE(has(text, "facts_rejected_total 1\n"));
        REQUIRE(has(text, "facts_used_total 5\n"));
    }

    /* An import reports each record once by what happened to it and each committed batch once: the two counters are
       how an operator sees a resume, a duplicate re-export and a quarantine without reading the log. */
    SECTION("the history-import counters follow their outcomes") {
        telemetry.history_import_record(core::HistoryImportStatus::imported);
        telemetry.history_import_record(core::HistoryImportStatus::imported);
        telemetry.history_import_record(core::HistoryImportStatus::skipped);
        telemetry.history_import_record(core::HistoryImportStatus::quarantined);
        telemetry.history_import_batch();
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(history_import_records_total{status="imported"} 2)"));
        REQUIRE(has(text, R"(history_import_records_total{status="skipped"} 1)"));
        REQUIRE(has(text, R"(history_import_records_total{status="quarantined"} 1)"));
        REQUIRE(has(text, "history_import_batches_total 1\n"));
    }

    /* The editor's reload: one increment per attempt, and a refused file is its own series so "the operator is
       editing" reads as traffic and a broken edit reads as `invalid` growing. */
    SECTION("the reload counter follows the reload's outcomes") {
        telemetry.config_reload(core::ReloadResult::applied);
        telemetry.config_reload(core::ReloadResult::restart_only);
        telemetry.config_reload(core::ReloadResult::invalid);
        telemetry.config_reload(core::ReloadResult::invalid);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(config_reload_total{result="applied"} 1)"));
        REQUIRE(has(text, R"(config_reload_total{result="restart_only"} 1)"));
        REQUIRE(has(text, R"(config_reload_total{result="unchanged"} 0)"));
        REQUIRE(has(text, R"(config_reload_total{result="invalid"} 2)"));
    }

    /* Mood's transition by the label it left — `error` included, for a proposal the handler refused — and every read
       of a chat's state: the components never become labels, so the series are the bands and the refusal. */
    SECTION("the mood counters follow the label and the loads") {
        telemetry.mood_update(core::MoodLabel::happy);
        telemetry.mood_update(core::MoodLabel::sad);
        telemetry.mood_update(core::MoodLabel::sad);
        telemetry.mood_update(core::MoodLabel::error);
        telemetry.mood_state_load();
        telemetry.mood_state_load();
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(mood_updates_total{label="sad"} 2)"));
        REQUIRE(has(text, R"(mood_updates_total{label="neutral"} 0)"));
        REQUIRE(has(text, R"(mood_updates_total{label="happy"} 1)"));
        REQUIRE(has(text, R"(mood_updates_total{label="error"} 1)"));
        REQUIRE(has(text, "mood_state_load_total 2\n"));
    }

    /* Every tick asks the policy once, a suppression is counted by the bound or gate that stopped it, and a message
       that went out is the third family: attempts minus sent minus suppressed is the number an operator watches. */
    SECTION("the proactive counters separate what asked, what was sent and what was refused") {
        telemetry.proactive_attempt();
        telemetry.proactive_attempt();
        telemetry.proactive_attempt();
        telemetry.proactive_suppressed(core::ProactiveSuppression::cooldown);
        telemetry.proactive_suppressed(core::ProactiveSuppression::quiet_hours);
        telemetry.proactive_suppressed(core::ProactiveSuppression::activity);
        telemetry.proactive_sent();
        const auto text = telemetry.render();
        REQUIRE(has(text, "proactive_attempts_total 3\n"));
        REQUIRE(has(text, "proactive_sent_total 1\n"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="cooldown"} 1)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="quiet_hours"} 1)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="activity"} 1)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="disabled"} 0)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="daily_budget"} 0)"));
        /* The tools' two: every tool of the build has its series before the first call, and an unregistered name is
           counted under `unknown` rather than a label the model wrote. */
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="list_chats"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="refused",tool="react_with_emoji"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="error",tool="unknown"} 0)"));
        REQUIRE(has(text, R"(tool_latency_seconds_count{status="",tool="search_messages"} 0)") == false);
        REQUIRE(has(text, R"(tool_latency_seconds_count{tool="search_messages"} 0)"));
        /* The retrieval metatool has its label too, and every ranking outcome has its series before the first
           lookup. */
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="find_tools"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="refused",tool="take_photo"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="error",tool="record_audio"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="mcp"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="empty"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="fallback"} 0)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="duplicate"} 0)"));
        REQUIRE(has(text, R"(proactive_suppressed_total{reason="resource"} 0)"));
    }

    /* The presence engine answers with one of three states, and every answer is one series: the label is the enum, so
       a run says how much of it was night, how much was an idle chat and how much a conversation. */
    SECTION("the activity state is a counter by the state the engine answered") {
        telemetry.activity_state(core::ActivityState::sleeping);
        telemetry.activity_state(core::ActivityState::chatting);
        telemetry.activity_state(core::ActivityState::chatting);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(activity_state_total{state="sleeping"} 1)"));
        REQUIRE(has(text, R"(activity_state_total{state="chatting"} 2)"));
        REQUIRE(has(text, R"(activity_state_total{state="idle"} 0)"));
    }

    /* The deferred queue reports one series per outcome, each row once, and the gauge of what still waits. */
    SECTION("the deferred queue is a counter by outcome and a gauge of what waits") {
        telemetry.turn_deferred(core::DeferredStatus::scheduled);
        telemetry.turn_deferred(core::DeferredStatus::scheduled);
        telemetry.turn_deferred(core::DeferredStatus::resumed);
        telemetry.set_deferred_pending(1);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(turn_deferred_total{status="scheduled"} 2)"));
        REQUIRE(has(text, R"(turn_deferred_total{status="resumed"} 1)"));
        REQUIRE(has(text, R"(turn_deferred_total{status="superseded"} 0)"));
        REQUIRE(has(text, R"(turn_deferred_total{status="expired"} 0)"));
        REQUIRE(has(text, R"(turn_deferred_total{status="failed"} 0)"));
        REQUIRE(has(text, "deferred_turns_pending 1\n"));
    }

    /* The tools' two families: the outcome is one of three words and the tool is the registry's own enum, so neither
       an argument nor a result can ever widen the label set. */
    SECTION("a tool call moves its counter and its latency under the registry's label") {
        telemetry.tool_call(core::ToolName::search_messages, core::ToolStatus::ok);
        telemetry.tool_call(core::ToolName::search_messages, core::ToolStatus::refused);
        telemetry.tool_call(core::ToolName::search_messages, core::ToolStatus::refused);
        telemetry.tool_call(core::ToolName::react_with_emoji, core::ToolStatus::ok);
        telemetry.observe_tool_execution(core::ToolName::search_messages, std::chrono::milliseconds(20));
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="search_messages"} 1)"));
        REQUIRE(has(text, R"(tool_calls_total{status="refused",tool="search_messages"} 2)"));
        REQUIRE(has(text, R"(tool_calls_total{status="ok",tool="react_with_emoji"} 1)"));
        REQUIRE(has(text, R"(tool_calls_total{status="error",tool="list_chats"} 0)"));
        REQUIRE(has(text, R"(tool_latency_seconds_count{tool="search_messages"} 1)"));
        REQUIRE(has(text, R"(tool_latency_seconds_count{tool="list_chats"} 0)"));
    }

    /* A scope refusal is its own series, and the call is still counted as refused: the two families answer different
       questions — how often the guard fired, and how the call ended. */
    SECTION("a scope refusal moves its own counter and the call's refused status") {
        telemetry.tool_scope_refused(core::ToolName::search_messages);
        telemetry.tool_call(core::ToolName::search_messages, core::ToolStatus::refused);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(tool_scope_refused_total{tool="search_messages"} 1)"));
        REQUIRE(has(text, R"(tool_scope_refused_total{tool="list_chats"} 0)"));
        REQUIRE(has(text, R"(tool_calls_total{status="refused",tool="search_messages"} 1)"));
    }

    /* The metatool's own family: one counter per ranking outcome, and an intent never becomes a label. */
    SECTION("a tool lookup moves its counter by the ranking's outcome") {
        telemetry.tool_lookup(core::ToolLookupStatus::ok);
        telemetry.tool_lookup(core::ToolLookupStatus::fallback);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(tool_lookup_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="empty"} 0)"));
        REQUIRE(has(text, R"(tool_lookup_total{status="fallback"} 1)"));
    }

    SECTION("no chat or user identifiers appear in any label") {
        telemetry.message_received(core::ReceiveStatus::accepted);
        const auto text = telemetry.render();
        /* `brain_waiting_chats` is a family name; what must never appear is a chat or user id as a label. */
        REQUIRE_FALSE(has(text, "chat_id"));
        REQUIRE_FALSE(has(text, "user_id"));
    }
}

TEST_CASE("telemetry: connection state is exposed as tg_health_connected, independent of authorization",
          "[telemetry][health]") {
    /* The session can be authorized while the network is blocked: authorized alone must not read as healthy. */
    tel::HealthState health;
    health.set_authorized(true);
    REQUIRE(health.authorized());
    REQUIRE_FALSE(health.connected());

    health.set_connected(true);
    REQUIRE(health.connected());
}

TEST_CASE("telemetry: unusable bind address is a config error", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("not-an-address");
    REQUIRE_FALSE(created.has_value());
    REQUIRE(created.error().code == core::ErrorCode::config_invalid);
}

/* The debug gauges a dashboard reads: the state the engine holds and why a proposal did or did not move it, the
   profile the reply path holds, and the configuration watch behind the reloads. */
TEST_CASE("telemetry: the state gauges and the watcher answer the last event", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    telemetry.set_mood(core::MoodLabel::happy, 0.6, 0.7, 0.8);
    telemetry.mood_proposal(core::MoodProposal::invalid);
    telemetry.set_personality_profile(3, 4, core::Timestamp{std::chrono::seconds{1000}});
    telemetry.set_config_watch(true);
    telemetry.config_watch_change();

    const auto text = telemetry.render();
    REQUIRE(has(text, "mood_valence 0.6\n"));
    REQUIRE(has(text, "mood_arousal 0.7\n"));
    REQUIRE(has(text, "mood_energy 0.8\n"));
    REQUIRE(has(text, R"(mood_label{mood="sad"} 0)"));
    REQUIRE(has(text, R"(mood_label{mood="neutral"} 0)"));
    REQUIRE(has(text, R"(mood_label{mood="happy"} 1)"));
    REQUIRE(has(text, R"(mood_proposals_total{outcome="invalid"} 1)"));
    REQUIRE(has(text, R"(mood_proposals_total{outcome="applied"} 0)"));
    REQUIRE(has(text, "personality_version 3\n"));
    REQUIRE(has(text, "personality_examples 4\n"));
    REQUIRE(has(text, "personality_approved_timestamp_seconds 1000\n"));
    REQUIRE(has(text, "config_watch_ready 1\n"));
    REQUIRE(has(text, "config_watch_changes_total 1\n"));
    /* The instant is a clock reading, so the case asserts it moved rather than pinning the scrape's formatting. The
       name also appears in the family's HELP line, so the search starts at a line. */
    const std::string line = "\nconfig_watch_last_change_timestamp_seconds ";
    const auto at = text.find(line);
    REQUIRE(at != std::string::npos);
    REQUIRE(std::stod(text.substr(at + line.size())) > 0.0);
}
