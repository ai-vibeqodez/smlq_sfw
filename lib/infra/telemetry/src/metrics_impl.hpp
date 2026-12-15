/** @file metrics_impl.hpp Telemetry::Impl and the health collector behind it — the state the registry is built into */

/* A private src/ header, not an include/: the family table and the state it lives in are one responsibility, apart
   from the server that serves them and from the calls a domain makes (metrics_report.cpp). Split from metrics.cpp
   when that file crossed the 500-line ceiling. */

#ifndef TELEMETRY_SRC_METRICS_IMPL_HPP
#define TELEMETRY_SRC_METRICS_IMPL_HPP

#include "telemetry/metrics.hpp"

#include "metrics_labels.hpp"
#include "metrics_server.hpp"

#include <prometheus/collectable.h>
#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/metric_family.h>
#include <prometheus/registry.h>

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace aw::smlq_sfw::telemetry {

/* Prometheus gauges for HealthState; served on /health and /metrics. Defined by metrics.cpp beside the server that
   serves it. */
class HealthCollectable final : public prometheus::Collectable {
public:
    explicit HealthCollectable(const HealthState& state)
        : state_(state) {}

    [[nodiscard]] std::vector<prometheus::MetricFamily> Collect() const override;

private:
    const HealthState& state_;
};

struct Telemetry::Impl {
    HealthState health;
    std::shared_ptr<prometheus::Registry> registry = std::make_shared<prometheus::Registry>();
    std::shared_ptr<HealthCollectable> health_collectable = std::make_shared<HealthCollectable>(health);
    std::array<prometheus::Counter*, kReceiveStatuses.size()> received{};
    /* Two dimensions: the kind of media a message carried and what the filter did with it. */
    std::array<std::array<prometheus::Counter*, kMediaStatuses.size()>, kMediaKinds.size()> media_received{};
    /* The hearing path: one outcome per request, and the latency of the call a cache hit skips. */
    std::array<prometheus::Counter*, kTranscriptionStatuses.size()> transcriptions{};
    prometheus::Histogram* transcription_latency = nullptr;
    /* The seeing path, the same pair: one outcome per request, and the latency of the call a cache hit skips. */
    std::array<prometheus::Counter*, kVisionStatuses.size()> vision{};
    prometheus::Histogram* vision_latency = nullptr;
    /* The speech path, the same pair: one outcome per request, and the latency of the call a cache hit skips. */
    std::array<prometheus::Counter*, kTtsStatuses.size()> tts{};
    prometheus::Histogram* tts_latency = nullptr;
    /* The speech cache's two: the notes read back instead of synthesized, and the bytes its directory holds. */
    prometheus::Counter* tts_cache_hits = nullptr;
    prometheus::Gauge* tts_cache_bytes = nullptr;
    /* The image generator's four: one request's outcome, a job's time, the waiting requests and the media sent. */
    std::array<prometheus::Counter*, kImageGenerationStatuses.size()> image_generations{};
    prometheus::Histogram* image_job_latency = nullptr;
    prometheus::Gauge* image_queue_depth = nullptr;
    std::array<prometheus::Counter*, kGeneratedMediaKinds.size()> generated_media{};
    /* The web source's three: one fetch's outcome, its time, and the body bytes read from the web. */
    std::array<prometheus::Counter*, kWebFetchStatuses.size()> web_fetches{};
    prometheus::Histogram* web_fetch_latency = nullptr;
    prometheus::Counter* web_bytes = nullptr;
    /* The poll's one: every document it offered the store, by what became of it. */
    std::array<prometheus::Counter*, kWebItemStatuses.size()> web_items{};
    /* The MCP client's three: the configured servers by transport and state, one call's outcome, and its time. */
    std::array<std::array<prometheus::Gauge*, kMcpServerStates.size()>, kMcpTransports.size()> mcp_servers{};
    std::array<prometheus::Counter*, kMcpCallStatuses.size()> mcp_tool_calls{};
    prometheus::Histogram* mcp_tool_latency = nullptr;
    /* The catalog's two: the MCP tools in it now, and the listed ones it refused by reason. */
    prometheus::Gauge* mcp_tools_discovered = nullptr;
    std::array<prometheus::Counter*, kMcpToolRejectReasons.size()> mcp_tools_rejected{};
    /* The release's four: handler exceptions, active chats, database bytes and the last verified backup instant. The
       active-chat table keeps ids only in memory to count distinct chats; none of it reaches a label. */
    prometheus::Counter* bus_handler_failures = nullptr;
    prometheus::Gauge* active_chats_gauge = nullptr;
    prometheus::Gauge* storage_bytes = nullptr;
    prometheus::Gauge* backup_last_success = nullptr;
    std::mutex active_chats_mutex;
    std::unordered_map<core::ChatId, std::chrono::system_clock::time_point> active_chats_seen;
    std::array<prometheus::Counter*, kSendStatuses.size()> sent{};
    prometheus::Histogram* processing = nullptr;
    std::array<prometheus::Counter*, kLlmStatuses.size()> llm{};
    /* Families, not arrays: the provider label is a configured, bounded name, so its series follow the config. */
    prometheus::Family<prometheus::Counter>* llm_providers = nullptr;
    prometheus::Family<prometheus::Counter>* llm_provider_tokens = nullptr;
    prometheus::Family<prometheus::Counter>* llm_provider_skipped = nullptr;
    prometheus::Histogram* llm_generation = nullptr;
    /* A streamed reply's two: the wait before its first text, and the streams that failed. */
    prometheus::Histogram* llm_first_token = nullptr;
    prometheus::Counter* reply_stream_failures = nullptr;
    std::array<prometheus::Counter*, kReplyStatuses.size()> reply_chunks{};
    prometheus::Histogram* llm_tool_rounds = nullptr;
    prometheus::Gauge* waiting_chats = nullptr;
    std::array<prometheus::Counter*, kBrainDropReasons.size()> brain_dropped{};
    std::array<prometheus::Counter*, kMemoryStatuses.size()> memory_saved{};
    std::array<prometheus::Counter*, kMemoryStatuses.size()> memory_read{};
    std::array<prometheus::Counter*, kMemoryStatuses.size()> memory_deleted{};
    std::array<prometheus::Counter*, kSqliteErrorKinds.size()> sqlite_errors{};
    std::array<prometheus::Counter*, kEmbeddingStatuses.size()> embeddings{};
    prometheus::Histogram* memory_search = nullptr;
    prometheus::Histogram* memory_search_hits = nullptr;
    std::array<prometheus::Counter*, kRecallGateStatuses.size()> recall_gates{};
    std::array<prometheus::Counter*, kQueryRewriteStatuses.size()> query_rewrites{};
    /* The recall reranker's two: the stage outcome and the call's own time. */
    std::array<prometheus::Counter*, kRerankStatuses.size()> reranks{};
    prometheus::Histogram* rerank_latency = nullptr;
    prometheus::Histogram* memory_search_top_score = nullptr;
    /* The web search's two: its time and the hits one successful search returned, over recall's own query. */
    prometheus::Histogram* web_search = nullptr;
    prometheus::Histogram* web_search_hits = nullptr;
    prometheus::Counter* facts_written = nullptr;
    prometheus::Counter* facts_rejected = nullptr;
    prometheus::Counter* facts_used = nullptr;
    std::array<prometheus::Counter*, kHistoryImportStatuses.size()> import_records{};
    prometheus::Counter* import_batches = nullptr;
    /* A family, not an array: the label is an approved version number, so the series follow the approvals. */
    prometheus::Family<prometheus::Counter>* personality_loads = nullptr;
    prometheus::Counter* personality_redactions = nullptr;
    std::array<prometheus::Counter*, kReloadResults.size()> reloads{};
    /* The watch behind the reload: whether one runs, how many changes it reported and when the last one landed. */
    prometheus::Gauge* config_watch_ready = nullptr;
    prometheus::Counter* config_watch_changes = nullptr;
    prometheus::Gauge* config_watch_last_change = nullptr;
    std::array<prometheus::Counter*, kMoodLabels.size()> mood_updates{};
    std::array<prometheus::Counter*, kMoodProposals.size()> mood_proposals{};
    prometheus::Counter* mood_loads = nullptr;
    /* The state as it is now: the three components and one 1/0 series per band. */
    prometheus::Gauge* mood_valence = nullptr;
    prometheus::Gauge* mood_arousal = nullptr;
    prometheus::Gauge* mood_energy = nullptr;
    std::array<prometheus::Gauge*, kMoodBands.size()> mood_bands{};
    /* A contact's standing: the transition by the label it left, and why a reply's proposal asked for it or not. */
    std::array<prometheus::Counter*, kAttitudeLabels.size()> attitude_updates{};
    std::array<prometheus::Counter*, kAttitudeProposals.size()> attitude_proposals{};
    /* The approved profile the reply path holds: its version, its example count and its approval instant. */
    prometheus::Gauge* personality_version = nullptr;
    prometheus::Gauge* personality_examples = nullptr;
    prometheus::Gauge* personality_approved = nullptr;
    prometheus::Counter* proactive_attempts = nullptr;
    prometheus::Counter* proactive_sent = nullptr;
    std::array<prometheus::Counter*, kProactiveSuppressions.size()> proactive_suppressed{};
    std::array<prometheus::Counter*, kActivityStates.size()> activity_states{};
    std::array<prometheus::Counter*, kDeferredStatuses.size()> deferred{};
    prometheus::Gauge* deferred_pending = nullptr;
    /* Two dimensions: the tool's bounded label and the call's outcome. */
    std::array<std::array<prometheus::Counter*, kToolStatuses.size()>, kToolNames.size()> tool_calls{};
    std::array<prometheus::Histogram*, kToolNames.size()> tool_latency{};
    /* The scope guard's own family: one series per tool label. */
    std::array<prometheus::Counter*, kToolNames.size()> tool_scope_refused{};
    /* The retrieval metatool's own family: one series per ranking outcome. */
    std::array<prometheus::Counter*, kToolLookupStatuses.size()> tool_lookups{};
    /* The management path: three counter families by an operation's bounded label and outcome — the account's own
       operations, a chat's messages and the Groups phase's membership changes — the operation's own time, the counters
       with no label: the owner check's refusals, the flood waits honoured and the confirmations that lapsed unused, the
       bytes of a file transfer by its direction, and the membership changes that were applied. */
    std::array<std::array<prometheus::Counter*, kManagementStatuses.size()>, core::kManagementOps.size()>
        management_ops{};
    std::array<std::array<prometheus::Counter*, kManagementStatuses.size()>, core::kManagementOps.size()> message_ops{};
    std::array<std::array<prometheus::Counter*, kManagementStatuses.size()>, core::kManagementOps.size()> group_ops{};
    std::array<prometheus::Histogram*, core::kManagementOps.size()> management_latency{};
    prometheus::Counter* permission_denied = nullptr;
    prometheus::Counter* flood_wait = nullptr;
    prometheus::Counter* confirmation_expiry = nullptr;
    /* One series per transfer direction: the bytes moved, counted once a transfer is over. */
    std::array<prometheus::Counter*, kMediaTransferDirections.size()> media_transfers{};
    /* One series with no label: the membership changes the account applied, whoever asked which of the four. */
    prometheus::Counter* group_membership_changes = nullptr;
    /* Declared last: the HTTP server stops first, before anything it reads is destroyed. */
    std::unique_ptr<MetricsServer> server;
};

} // namespace aw::smlq_sfw::telemetry

#endif // TELEMETRY_SRC_METRICS_IMPL_HPP
