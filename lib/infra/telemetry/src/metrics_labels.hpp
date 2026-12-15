/** @file metrics_labels.hpp The bounded label vocabularies and the histogram buckets the metric registry is built
    from: one spelling per enum value, the table the series and a log line share */

#ifndef TELEMETRY_METRICS_LABELS_HPP
#define TELEMETRY_METRICS_LABELS_HPP

/* A private src/ header, not an include/: this is the registry's own vocabulary. Split from metrics.cpp when that file
   crossed the 500-line ceiling — the buckets and the label spellings are one responsibility, apart from the server. */

#include "core/telemetry/itelemetry.hpp"

#include <array>

namespace aw::smlq_sfw::telemetry {

inline constexpr std::array<core::ReceiveStatus, 2> kReceiveStatuses{core::ReceiveStatus::accepted,
                                                                     core::ReceiveStatus::filtered};
inline constexpr std::array<core::SendStatus, 3> kSendStatuses{core::SendStatus::ok, core::SendStatus::error,
                                                               core::SendStatus::dropped};
inline constexpr std::array<core::LlmStatus, 5> kLlmStatuses{core::LlmStatus::ok, core::LlmStatus::unavailable,
                                                             core::LlmStatus::timeout, core::LlmStatus::rate_limited,
                                                             core::LlmStatus::invalid_response};
/* A streamed reply's family: a piece of the reply, the fallback a failed stream left, or a delivery shutdown
   ended. The series exist before the first reply streams.
*/
inline constexpr std::array<core::ReplyStatus, 3> kReplyStatuses{core::ReplyStatus::ok, core::ReplyStatus::fallback,
                                                                 core::ReplyStatus::cancelled};
inline constexpr std::array<core::BrainDropReason, 2> kBrainDropReasons{core::BrainDropReason::lane_full,
                                                                        core::BrainDropReason::inflight};
inline constexpr std::array<core::MemoryStatus, 2> kMemoryStatuses{core::MemoryStatus::ok, core::MemoryStatus::error};
inline constexpr std::array<core::SqliteErrorKind, 3> kSqliteErrorKinds{
    core::SqliteErrorKind::busy, core::SqliteErrorKind::schema, core::SqliteErrorKind::query};
inline constexpr std::array<core::EmbeddingStatus, 3> kEmbeddingStatuses{
    core::EmbeddingStatus::ok, core::EmbeddingStatus::error, core::EmbeddingStatus::dimension_mismatch};
inline constexpr std::array<core::RecallGateStatus, 2> kRecallGateStatuses{core::RecallGateStatus::searched,
                                                                           core::RecallGateStatus::skipped};
inline constexpr std::array<core::QueryRewriteStatus, 3> kQueryRewriteStatuses{
    core::QueryRewriteStatus::ok, core::QueryRewriteStatus::fallback, core::QueryRewriteStatus::skipped};
inline constexpr std::array<core::RerankStatus, 3> kRerankStatuses{core::RerankStatus::ok, core::RerankStatus::disabled,
                                                                   core::RerankStatus::error};
inline constexpr std::array<core::HistoryImportStatus, 3> kHistoryImportStatuses{
    core::HistoryImportStatus::imported, core::HistoryImportStatus::skipped, core::HistoryImportStatus::quarantined};
inline constexpr std::array<core::ReloadResult, 4> kReloadResults{
    core::ReloadResult::applied, core::ReloadResult::restart_only, core::ReloadResult::unchanged,
    core::ReloadResult::invalid};
inline constexpr std::array<core::MoodLabel, 4> kMoodLabels{core::MoodLabel::sad, core::MoodLabel::neutral,
                                                            core::MoodLabel::happy, core::MoodLabel::error};
/* The three bands a state can be in: `error` is the label of a refused proposal, never of a state, so it has no band
   series. */
inline constexpr std::array<core::MoodLabel, 3> kMoodBands{core::MoodLabel::sad, core::MoodLabel::neutral,
                                                           core::MoodLabel::happy};
inline constexpr std::array<core::MoodProposal, 5> kMoodProposals{
    core::MoodProposal::applied, core::MoodProposal::unanswered, core::MoodProposal::invalid,
    core::MoodProposal::unstored, core::MoodProposal::cancelled};
/* A contact's standing, every value the engine can derive, and the proposal outcomes beside it: the series exist before
   the first contact writes. */
inline constexpr std::array<core::AttitudeLabel, 5> kAttitudeLabels{
    core::AttitudeLabel::stranger, core::AttitudeLabel::neutral, core::AttitudeLabel::friendly,
    core::AttitudeLabel::close, core::AttitudeLabel::hostile};
inline constexpr std::array<core::AttitudeProposal, 5> kAttitudeProposals{
    core::AttitudeProposal::applied, core::AttitudeProposal::unanswered, core::AttitudeProposal::invalid,
    core::AttitudeProposal::unstored, core::AttitudeProposal::cancelled};
inline constexpr std::array<core::ActivityState, 3> kActivityStates{
    core::ActivityState::sleeping, core::ActivityState::idle, core::ActivityState::chatting};
inline constexpr std::array<core::DeferredStatus, 5> kDeferredStatuses{
    core::DeferredStatus::scheduled, core::DeferredStatus::resumed, core::DeferredStatus::superseded,
    core::DeferredStatus::expired, core::DeferredStatus::failed};
inline constexpr std::array<core::ProactiveSuppression, 7> kProactiveSuppressions{
    core::ProactiveSuppression::disabled, core::ProactiveSuppression::quiet_hours,
    core::ProactiveSuppression::cooldown, core::ProactiveSuppression::daily_budget,
    core::ProactiveSuppression::activity, core::ProactiveSuppression::duplicate,
    core::ProactiveSuppression::resource};
/* Every tool a build ships, Brain's `find_tools` metatool, the one `mcp` label an MCP server's tool is counted under
   and the one `management` label every owner-command tool is counted under, plus the label an unregistered name is
   counted under: the series exist before the first call, so a dashboard does not come alive one tool at a time. */
inline constexpr std::array<core::ToolName, 13> kToolNames{
    core::ToolName::unknown,         core::ToolName::list_chats,   core::ToolName::view_messages_around,
    core::ToolName::search_messages, core::ToolName::search_chats, core::ToolName::react_with_emoji,
    core::ToolName::remember_note,   core::ToolName::search_notes, core::ToolName::take_photo,
    core::ToolName::find_tools,      core::ToolName::record_audio, core::ToolName::mcp,
    core::ToolName::management};
inline constexpr std::array<core::ToolStatus, 3> kToolStatuses{core::ToolStatus::ok, core::ToolStatus::refused,
                                                               core::ToolStatus::error};
/* What a `find_tools` lookup ranked: the metatool's own family, with the two fallbacks it can end in. */
inline constexpr std::array<core::ToolLookupStatus, 3> kToolLookupStatuses{
    core::ToolLookupStatus::ok, core::ToolLookupStatus::empty, core::ToolLookupStatus::fallback};
/* The management path's two dimensions: every operation the contract names (core's own list, so an operation is never
   sampled in one place and forgotten in another) and every answer the gate gives. A target's id and a command's
   arguments are never labels, and the series exist before the first owner command. The account's own operations, a
   chat's messages and the Groups phase's four are three counter families — `management_ops_total`, `message_ops_total`
   and `group_ops_total` — while one latency histogram spans them all, because it is one path and one TDLib request per
   operation. */
inline constexpr std::array<core::ManagementStatus, 4> kManagementStatuses{
    core::ManagementStatus::applied, core::ManagementStatus::refused, core::ManagementStatus::denied,
    core::ManagementStatus::failed};
/* The two directions a management transfer moves bytes in. The series exist before the first transfer. */
inline constexpr std::array<core::MediaTransferDirection, 2> kMediaTransferDirections{
    core::MediaTransferDirection::upload, core::MediaTransferDirection::download};
/* Every kind a message can carry, `unknown` included, and the two outcomes the inbound filter has. The series exist
   before the first media arrives; `unknown` is an attachment nobody typed, which the filter drops as non-text. */
inline constexpr std::array<core::channel::MediaKind, 7> kMediaKinds{
    core::channel::MediaKind::unknown,   core::channel::MediaKind::photo,    core::channel::MediaKind::voice,
    core::channel::MediaKind::video,     core::channel::MediaKind::document, core::channel::MediaKind::sticker,
    core::channel::MediaKind::video_note};
inline constexpr std::array<core::MediaStatus, 2> kMediaStatuses{core::MediaStatus::accepted,
                                                                 core::MediaStatus::dropped};
/* The hearing path's other family: one request's outcome, and a cache hit moves none of them. */
inline constexpr std::array<core::TranscriptionStatus, 3> kTranscriptionStatuses{
    core::TranscriptionStatus::ok, core::TranscriptionStatus::error, core::TranscriptionStatus::timeout};
/* The seeing path's family, the same three outcomes for the same reason. */
inline constexpr std::array<core::VisionStatus, 3> kVisionStatuses{core::VisionStatus::ok, core::VisionStatus::error,
                                                                   core::VisionStatus::timeout};
/* The speech path's family, the same three outcomes for the same reason; a request refused before any connection
   moves none of them. */
inline constexpr std::array<core::TtsStatus, 3> kTtsStatuses{core::TtsStatus::ok, core::TtsStatus::error,
                                                             core::TtsStatus::timeout};
/* The image generator's family: one request's outcome, and a call that shutdown cancelled moves none of them. */
inline constexpr std::array<core::ImageGenerationStatus, 4> kImageGenerationStatuses{
    core::ImageGenerationStatus::ok, core::ImageGenerationStatus::job_fail, core::ImageGenerationStatus::output_invalid,
    core::ImageGenerationStatus::timeout};
/* One kind of generated media in this build; the Voice phase adds its own value with the phase that sends it. */
inline constexpr std::array<core::GeneratedMediaKind, 2> kGeneratedMediaKinds{core::GeneratedMediaKind::image,
                                                                              core::GeneratedMediaKind::audio};
/* The web source's family: one fetch's outcome — a document, a page refused whole, a fetch with no answer, a deadline. */
inline constexpr std::array<core::WebFetchStatus, 4> kWebFetchStatuses{
    core::WebFetchStatus::ok, core::WebFetchStatus::rejected, core::WebFetchStatus::error,
    core::WebFetchStatus::timeout};
/* The poll's family: one offered document's outcome — a new row, a repeat the store refused, a store failure. */
inline constexpr std::array<core::WebItemStatus, 3> kWebItemStatuses{
    core::WebItemStatus::stored, core::WebItemStatus::duplicate, core::WebItemStatus::error};
/* The MCP client's families: both transports and all three server states exist before the first server answers, so
   a dashboard reads a failed server as a count and not as an absence; one call's outcome has its four labels. */
inline constexpr std::array<core::McpTransport, 2> kMcpTransports{core::McpTransport::http, core::McpTransport::stdio};
inline constexpr std::array<core::McpServerState, 3> kMcpServerStates{
    core::McpServerState::connected, core::McpServerState::failed, core::McpServerState::disabled};
inline constexpr std::array<core::McpToolRejectReason, 3> kMcpToolRejectReasons{
    core::McpToolRejectReason::name, core::McpToolRejectReason::schema, core::McpToolRejectReason::bound};
inline constexpr std::array<core::McpCallStatus, 4> kMcpCallStatuses{
    core::McpCallStatus::ok, core::McpCallStatus::error, core::McpCallStatus::timeout,
    core::McpCallStatus::unknown_tool};
/* The processing path is the presence pause plus the generation, and a generation may run to its 45-second
   deadline: the histogram has to resolve that range, or every slow reply lands in +Inf. */
inline constexpr std::array<double, 16> kProcessingBuckets{0.001, 0.005, 0.01, 0.025, 0.05, 0.1,  0.25, 0.5,
                                                           1.0,   2.5,   5.0,  10.0,  20.0, 30.0, 45.0, 60.0};
/* Up to the generation deadline, so the top bucket is the timeout itself. */
inline constexpr std::array<double, 13> kGenerationBuckets{0.05, 0.1, 0.25, 0.5,  1.0,  2.0, 3.0,
                                                           5.0,  8.0, 12.0, 20.0, 30.0, 45.0};
/* The first text of a streamed reply is bounded by the stream's thirty-second first-chunk deadline, so the top
   bucket is that bound: a stream cut before it wrote one is the +Inf edge rather than another number. */
inline constexpr std::array<double, 13> kFirstTokenBuckets{0.05, 0.1, 0.25, 0.5,  1.0,  2.0, 3.0,
                                                           5.0,  8.0, 12.0, 20.0, 25.0, 30.0};
/* A local SQLite search over 32 rows is sub-millisecond; the top bucket still resolves a stalled disk. */
inline constexpr std::array<double, 13> kSearchBuckets{0.0001, 0.00025, 0.0005, 0.001, 0.0025, 0.005, 0.01,
                                                       0.025,  0.05,    0.1,    0.25,  0.5,    1.0};
/* The candidate window is 32 and the rerank reads at most 16, so 16 is the top bucket. */
inline constexpr std::array<double, 6> kSearchHitBuckets{0.0, 1.0, 2.0, 4.0, 8.0, 16.0};
/* A rerank is bounded by its ten-second total deadline, so the top bucket is that bound. */
inline constexpr std::array<double, 11> kRerankBuckets{0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0, 10.0};
/* Cosine similarity runs from -1 to 1, and 1 is an identical direction: the top bucket is the whole score range. */
inline constexpr std::array<double, 12> kSearchScoreBuckets{-1.0, 0.0, 0.1, 0.2, 0.3, 0.4,
                                                            0.5,  0.6, 0.7, 0.8, 0.9, 1.0};
/* One round is a plain reply; the loop's own ceiling is the last bucket, so a turn that reached it is the +Inf edge
   rather than another number. */
inline constexpr std::array<double, 4> kToolRoundBuckets{1.0, 2.0, 3.0, 4.0};
/* A transcription is bounded by the adapter's twenty-second deadline, so the top bucket is that bound: a call that was
   cut is the +Inf edge rather than another number. A five-minute note is a few hundred kilobytes, so the whole range is
   microseconds to seconds. */
inline constexpr std::array<double, 11> kTranscriptionBuckets{0.01, 0.05, 0.1,  0.25, 0.5, 1.0,
                                                              2.0,  5.0,  10.0, 15.0, 20.0};
/* A description is bounded by the adapter's thirty-second deadline, so the top bucket is that bound. An image is one
   forward pass with a short prompt, so the whole range is seconds. */
inline constexpr std::array<double, 12> kVisionBuckets{0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 8.0, 12.0, 20.0, 30.0};
/* A synthesis is bounded by the adapter's 120-second deadline, so the top bucket is that bound. Piper speaks at
   about its real-time factor on one core, so a note of up to a minute of speech is seconds to tens of seconds. */
inline constexpr std::array<double, 13> kTtsBuckets{0.5,  1.0,  2.0,  3.0,  5.0,  8.0,  12.0,
                                                    20.0, 30.0, 45.0, 60.0, 90.0, 120.0};
/* An image job is bounded by the generator's ten-minute deadline, its queue wait included, so the top bucket is that
   bound: a job cut by the deadline is the last bucket and not +Inf. A 1024×1024 picture is tens of seconds. */
inline constexpr std::array<double, 12> kImageJobBuckets{1.0,  2.0,   5.0,   10.0,  20.0,  30.0,
                                                         60.0, 120.0, 180.0, 300.0, 420.0, 600.0};
/* A tool call is one in-process query or one TDLib request, and its executor's deadline is ten seconds: the top
   bucket is that bound, so a call that was cut is the +Inf edge rather than another number. */
inline constexpr std::array<double, 12> kToolCallBuckets{0.005, 0.01, 0.025, 0.05, 0.1, 0.25,
                                                         0.5,   1.0,  2.5,   5.0,  7.5, 10.0};
/* A web fetch is bounded by `web.fetch_timeout_sec`, 10 s by default, so the top bucket is that bound: a fetch cut
   by the deadline is the last bucket and not +Inf. A public page answers in a second or two. */
inline constexpr std::array<double, 10> kWebFetchBuckets{0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 8.0, 10.0};

inline const char* label(core::ReceiveStatus status) {
    return status == core::ReceiveStatus::accepted ? "accepted" : "filtered";
}

inline const char* label(core::SendStatus status) {
    switch (status) {
    case core::SendStatus::ok:
        return "ok";
    case core::SendStatus::error:
        return "error";
    case core::SendStatus::dropped:
        return "dropped";
    }
    return "error";
}

inline const char* label(core::LlmStatus status) {
    switch (status) {
    case core::LlmStatus::ok:
        return "ok";
    case core::LlmStatus::unavailable:
        return "unavailable";
    case core::LlmStatus::timeout:
        return "timeout";
    case core::LlmStatus::rate_limited:
        return "rate_limited";
    case core::LlmStatus::invalid_response:
        return "invalid_response";
    }
    return "unavailable";
}

inline const char* label(core::ProviderStatus status) {
    return core::provider_status_name(status).data();
}

inline const char* label(core::ProviderSkipReason reason) {
    return core::provider_skip_reason_name(reason).data();
}

inline const char* label(core::BrainDropReason reason) {
    return reason == core::BrainDropReason::lane_full ? "lane_full" : "inflight";
}

inline const char* label(core::MemoryStatus status) {
    return status == core::MemoryStatus::ok ? "ok" : "error";
}

inline const char* label(core::SqliteErrorKind kind) {
    switch (kind) {
    case core::SqliteErrorKind::busy:
        return "busy";
    case core::SqliteErrorKind::schema:
        return "schema";
    case core::SqliteErrorKind::query:
        return "query";
    }
    return "query";
}

inline const char* label(core::EmbeddingStatus status) {
    switch (status) {
    case core::EmbeddingStatus::ok:
        return "ok";
    case core::EmbeddingStatus::error:
        return "error";
    case core::EmbeddingStatus::dimension_mismatch:
        return "dimension_mismatch";
    }
    return "error";
}

inline const char* label(core::RecallGateStatus status) {
    return status == core::RecallGateStatus::searched ? "searched" : "skipped";
}

inline const char* label(core::QueryRewriteStatus status) {
    switch (status) {
    case core::QueryRewriteStatus::ok:
        return "ok";
    case core::QueryRewriteStatus::fallback:
        return "fallback";
    case core::QueryRewriteStatus::skipped:
        return "skipped";
    }
    return "fallback";
}

inline const char* label(core::RerankStatus status) {
    switch (status) {
    case core::RerankStatus::ok:
        return "ok";
    case core::RerankStatus::disabled:
        return "disabled";
    case core::RerankStatus::error:
        return "error";
    }
    return "error";
}

inline const char* label(core::HistoryImportStatus status) {
    switch (status) {
    case core::HistoryImportStatus::imported:
        return "imported";
    case core::HistoryImportStatus::skipped:
        return "skipped";
    case core::HistoryImportStatus::quarantined:
        return "quarantined";
    }
    return "skipped";
}

inline const char* label(core::ReloadResult result) {
    switch (result) {
    case core::ReloadResult::applied:
        return "applied";
    case core::ReloadResult::restart_only:
        return "restart_only";
    case core::ReloadResult::unchanged:
        return "unchanged";
    case core::ReloadResult::invalid:
        return "invalid";
    }
    return "invalid";
}

/* The one table the metric set and the log share, so a series and its line spell the label the same way. */
inline const char* label(core::ReplyStatus status) {
    return core::reply_status_name(status).data();
}

inline const char* label(core::MoodLabel mood) {
    return core::mood_label_name(mood).data();
}

inline const char* label(core::MoodProposal outcome) {
    return core::mood_proposal_name(outcome).data();
}

inline const char* label(core::AttitudeLabel standing) {
    return core::attitude_label_name(standing).data();
}

inline const char* label(core::AttitudeProposal outcome) {
    return core::attitude_proposal_name(outcome).data();
}

inline const char* label(core::ActivityState state) {
    return core::activity_state_name(state).data();
}

inline const char* label(core::DeferredStatus status) {
    return core::deferred_status_name(status).data();
}

inline const char* label(core::ProactiveSuppression reason) {
    return core::proactive_suppression_name(reason).data();
}

inline const char* label(core::ToolName tool) {
    return core::tool_name(tool).data();
}

inline const char* label(core::ToolStatus status) {
    return core::tool_status_name(status).data();
}

inline const char* label(core::ToolLookupStatus status) {
    return core::tool_lookup_status_name(status).data();
}

inline const char* label(core::channel::MediaKind kind) {
    switch (kind) {
    case core::channel::MediaKind::unknown:
        return "unknown";
    case core::channel::MediaKind::photo:
        return "photo";
    case core::channel::MediaKind::voice:
        return "voice";
    case core::channel::MediaKind::video:
        return "video";
    case core::channel::MediaKind::document:
        return "document";
    case core::channel::MediaKind::sticker:
        return "sticker";
    case core::channel::MediaKind::video_note:
        return "video_note";
    }
    return "unknown";
}

inline const char* label(core::MediaStatus status) {
    return status == core::MediaStatus::accepted ? "accepted" : "dropped";
}

inline const char* label(core::TranscriptionStatus status) {
    return core::transcription_status_name(status).data();
}

inline const char* label(core::VisionStatus status) {
    return core::vision_status_name(status).data();
}

inline const char* label(core::TtsStatus status) {
    return core::tts_status_name(status).data();
}

inline const char* label(core::ImageGenerationStatus status) {
    return core::image_generation_status_name(status).data();
}

inline const char* label(core::GeneratedMediaKind kind) {
    return core::generated_media_kind_name(kind).data();
}

inline const char* label(core::MediaTransferDirection direction) {
    return core::media_transfer_direction_name(direction).data();
}

inline const char* label(core::WebFetchStatus status) {
    return core::web_fetch_status_name(status).data();
}

inline const char* label(core::WebItemStatus status) {
    return core::web_item_status_name(status).data();
}

inline const char* label(core::ManagementOp op) {
    return core::management_op_name(op).data();
}

inline const char* label(core::ManagementStatus status) {
    return core::management_status_name(status).data();
}

inline const char* label(core::McpTransport transport) {
    return core::mcp_transport_name(transport).data();
}

inline const char* label(core::McpServerState state) {
    return core::mcp_server_state_name(state).data();
}

inline const char* label(core::McpCallStatus status) {
    return core::mcp_call_status_name(status).data();
}

inline const char* label(core::McpToolRejectReason reason) {
    return core::mcp_tool_reject_reason_name(reason).data();
}

} // namespace aw::smlq_sfw::telemetry

#endif // TELEMETRY_METRICS_LABELS_HPP
