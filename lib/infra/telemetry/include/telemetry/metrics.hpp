/** @file metrics.hpp The ITelemetry implementation the app injects: HealthState (lock-free values a domain writes
    and the /health page reads) and Telemetry, which owns the Prometheus registry and serves /metrics and
    /health on the bind address create() is given. */

#ifndef TELEMETRY_METRICS_HPP
#define TELEMETRY_METRICS_HPP

#include "core/error.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::telemetry {

/* Process health snapshot source: lock-free, written by domains, read by the HTTP server. */
class HealthState {
public:
    void set_authorized(bool value) noexcept { authorized_ = value; }
    void set_connected(bool value) noexcept { connected_ = value; }
    /* Only ever set: migrations run once, before the graph exists, and a failed one ends the start. */
    void set_migrations_complete() noexcept { migrations_complete_ = true; }
    void stamp_received() noexcept { last_received_ = unix_now(); }
    void stamp_sent() noexcept { last_sent_ = unix_now(); }
    void stamp_llm_ok() noexcept { last_llm_ok_ = unix_now(); }

    [[nodiscard]] bool authorized() const noexcept { return authorized_; }
    [[nodiscard]] bool connected() const noexcept { return connected_; }
    [[nodiscard]] bool migrations_complete() const noexcept { return migrations_complete_; }
    [[nodiscard]] double uptime_seconds() const noexcept {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count();
    }
    /* Unix seconds; 0 = never. */
    [[nodiscard]] std::int64_t last_received() const noexcept { return last_received_; }
    [[nodiscard]] std::int64_t last_sent() const noexcept { return last_sent_; }
    [[nodiscard]] std::int64_t last_llm_ok() const noexcept { return last_llm_ok_; }

private:
    static std::int64_t unix_now() noexcept {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    std::atomic<bool> authorized_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> migrations_complete_{false};
    std::atomic<std::int64_t> last_received_{0};
    std::atomic<std::int64_t> last_sent_{0};
    std::atomic<std::int64_t> last_llm_ok_{0};
};

/* The readiness answer and the status it is served with: what `/ready` writes. */
struct ReadinessAnswer {
    int status = 503;
    std::string body;
};

/**
 * Readiness: 200 with `ready` only while the session is authorized and connected, every migration of this build
 * ran, and the reply model answered at least once since the start; otherwise 503 with one line per failing
 * condition. Liveness is `/health`'s, not this: a dead model or a lost Telegram connection never ends the process,
 * so it must never fail the question "is this process alive".
 */
[[nodiscard]] ReadinessAnswer readiness_answer(const HealthState& health);

/**
 * Prometheus metrics + health, served over HTTP on `bind` ("host:port"):
 *   /metrics  all metrics and health gauges
 *   /health   health gauges only; the liveness page. It always answers 200, so a container health check greps
 *             `tg_health_authorized 1` and `tg_health_connected 1` — authorized alone is true for a session whose
 *             network is blocked. `llm_health_last_ok_timestamp_seconds` is informational and deliberately outside
 *             the check: a failed generation degrades to the fallback reply, and an unreachable model must not
 *             restart the bot
 *   /ready    the readiness answer (readiness_answer): 200 while the session, the schema and the model are all
 *             ready, 503 with the failing conditions in the body otherwise
 */
class Telemetry final : public core::ITelemetry {
public:
    /* config_invalid when the address cannot be bound. */
    static std::expected<std::unique_ptr<Telemetry>, core::Error> create(std::string_view bind);
    ~Telemetry() override;

    void set_authorized(bool authorized) override;
    void set_connection_state(core::ConnectionState state) override;
    void set_migrations_complete() override;
    void message_received(core::ReceiveStatus status) override;
    void media_received(core::channel::MediaKind kind, core::MediaStatus status) override;
    void transcription_request(core::TranscriptionStatus status) override;
    void observe_transcription_latency(std::chrono::duration<double> elapsed) override;
    void vision_request(core::VisionStatus status) override;
    void observe_vision_latency(std::chrono::duration<double> elapsed) override;
    void tts_request(core::TtsStatus status) override;
    void observe_tts_latency(std::chrono::duration<double> elapsed) override;
    void tts_cache_hit() override;
    void set_tts_cache_bytes(std::size_t bytes) override;
    void image_generation(core::ImageGenerationStatus status) override;
    void observe_image_job(std::chrono::duration<double> elapsed) override;
    void set_image_queue_depth(std::size_t waiting) override;
    void generated_media_bytes(core::GeneratedMediaKind kind, std::uint64_t bytes) override;
    void web_fetch(core::WebFetchStatus status) override;
    void observe_web_fetch_latency(std::chrono::duration<double> elapsed) override;
    void web_bytes(std::uint64_t bytes) override;
    void web_item(core::WebItemStatus status) override;
    void message_sent(core::SendStatus status) override;
    void observe_processing(std::chrono::duration<double> elapsed) override;
    void llm_request(core::LlmStatus status) override;
    void llm_provider_request(std::string_view provider, core::ProviderStatus status) override;
    void llm_provider_tokens(std::string_view provider, std::int64_t tokens) override;
    void llm_provider_skipped(std::string_view provider, core::ProviderSkipReason reason) override;
    void observe_llm_generation(std::chrono::duration<double> elapsed) override;
    void observe_llm_first_token(std::chrono::duration<double> elapsed) override;
    void reply_stream_failure() override;
    void reply_chunk(core::ReplyStatus status) override;
    void observe_tool_rounds(std::size_t rounds) override;
    void tool_call(core::ToolName tool, core::ToolStatus status) override;
    void observe_tool_execution(core::ToolName tool, std::chrono::duration<double> elapsed) override;
    void tool_scope_refused(core::ToolName tool) override;
    void tool_lookup(core::ToolLookupStatus status) override;
    void management_op(core::ManagementOp op, core::ManagementStatus status) override;
    void observe_management_op(core::ManagementOp op, std::chrono::duration<double> elapsed) override;
    void permission_denied() override;
    void flood_wait() override;
    void confirmation_expired(std::size_t swept) override;
    void media_transfer(core::MediaTransferDirection direction, std::uint64_t bytes) override;
    void group_membership_change() override;
    void set_waiting_chats(std::size_t chats) override;
    void brain_message_dropped(core::BrainDropReason reason) override;
    void memory_save(core::MemoryStatus status) override;
    void memory_read(core::MemoryStatus status) override;
    void memory_delete(core::MemoryStatus status) override;
    void sqlite_error(core::SqliteErrorKind kind) override;
    void embedding_request(core::EmbeddingStatus status) override;
    void observe_memory_search(std::chrono::duration<double> elapsed) override;
    void memory_search_hits(std::size_t hits) override;
    void recall_gate(core::RecallGateStatus status) override;
    void query_rewrite(core::QueryRewriteStatus status) override;
    void rerank_request(core::RerankStatus status) override;
    void observe_rerank_latency(std::chrono::duration<double> elapsed) override;
    void observe_memory_search_top_score(double score) override;
    void observe_web_search(std::chrono::duration<double> elapsed) override;
    void web_search_hits(std::size_t hits) override;
    void facts_written() override;
    void facts_rejected() override;
    void facts_used(std::size_t facts) override;
    void history_import_record(core::HistoryImportStatus status) override;
    void history_import_batch() override;
    void personality_profile_load(std::int64_t version) override;
    void personality_redaction(std::size_t removed) override;
    void set_personality_profile(std::int64_t version, std::size_t examples, core::Timestamp approved_at) override;
    void config_reload(core::ReloadResult result) override;
    void set_config_watch(bool watching) override;
    void config_watch_change() override;
    void mood_update(core::MoodLabel label) override;
    void mood_state_load() override;
    void mood_proposal(core::MoodProposal outcome) override;
    void attitude_update(core::AttitudeLabel label) override;
    void attitude_proposal(core::AttitudeProposal outcome) override;
    void set_mood(core::MoodLabel band, double valence, double arousal, double energy) override;
    void proactive_attempt() override;
    void proactive_suppressed(core::ProactiveSuppression reason) override;
    void proactive_sent() override;
    void activity_state(core::ActivityState state) override;
    void turn_deferred(core::DeferredStatus status) override;
    void set_deferred_pending(std::size_t turns) override;
    void set_mcp_servers(core::McpTransport transport, core::McpServerState state, std::size_t count) override;
    void mcp_tool_call(core::McpCallStatus status) override;
    void observe_mcp_tool_latency(std::chrono::duration<double> elapsed) override;
    void set_mcp_tools_discovered(std::size_t tools) override;
    void mcp_tool_rejected(core::McpToolRejectReason reason) override;
    void chat_active(core::ChatId chat_id) override;
    void bus_handler_failure() override;
    void set_storage_bytes(std::uint64_t bytes) override;
    void set_backup_last_success(core::Timestamp at) override;

    /* Prometheus text exposition of /metrics; for tests. */
    [[nodiscard]] std::string render() const;
    [[nodiscard]] const HealthState& health() const noexcept;

private:
    struct Impl;
    /* The image generator's four families, registered by create(): split into metrics_image.cpp by the file-size
       ceiling, and one responsibility — what a picture request reports. */
    static void build_image_families(Impl& impl);
    /* The web's families, likewise split into metrics_web.cpp: what one fetch and one polled document report. */
    static void build_web_families(Impl& impl);
    /* Recall's reranker, split into metrics_rerank.cpp: the stage outcome and the call's time. */
    static void build_rerank_families(Impl& impl);
    /* The MCP's families, split into metrics_mcp.cpp: the servers by state, the tools in the catalog, the rejected
       ones, one call's outcome and its time. */
    static void build_mcp_families(Impl& impl);
    /* The tools' four, likewise split into metrics_tools.cpp: what one call, one refused scope and one lookup report. */
    static void build_tool_families(Impl& impl);
    /* The management path's four, split into metrics_management.cpp: one owner command's outcome and time, and the two
       counters a refusal and a flood wait move. */
    static void build_management_families(Impl& impl);
    /* The release's four, split into metrics_release.cpp: bus handler failures, active chats, database bytes and the
       last verified backup's instant. */
    static void build_release_families(Impl& impl);
    /* The ordered providers' three, split into metrics_provider.cpp: each attempt's outcome, the successful call's
       token total and the daily-cap skips. */
    static void build_provider_families(Impl& impl);
    /* Recompute the active-chat gauge from the in-memory last-seen map; called when a message arrives and at scrape. */
    void refresh_active_chats() const;
    explicit Telemetry(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace aw::smlq_sfw::telemetry

#endif // TELEMETRY_METRICS_HPP
