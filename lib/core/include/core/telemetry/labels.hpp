/** @file labels.hpp The bounded label vocabularies of the telemetry contract — one enum per label and the one spelling
    of each value, with the two mappings from a core code — split from the interface that takes them, which includes
    this header */

#ifndef CORE_TELEMETRY_LABELS_HPP
#define CORE_TELEMETRY_LABELS_HPP

/* The management vocabulary — `ManagementOp` and `ManagementStatus`, with their one spelling — is the channel's own
   contract rather than a second copy here, because a typed command, an audit row and this metric set spell an
   operation the same way. */
#include "core/channel/management.hpp"
#include "core/channel/message.hpp"
#include "core/error.hpp"

#include <cstdint>
#include <string_view>

namespace aw::smlq_sfw::core {

/* Label values are enums, never strings: the label set is bounded at compile time and can not carry chat or user ids.
   Each enum, its one spelling and the mappings from a core code live here — read by the interface (itelemetry.hpp),
   the implementation (telemetry/metrics.hpp) and a log line alike.
   `accepted` = published to the bus, `filtered` = dropped by allowlist/dedupe/rate limit/empty text. */
enum class ReceiveStatus : std::uint8_t { accepted, filtered };
/* `dropped` = skipped before reaching Telegram (not authorized). */
enum class SendStatus : std::uint8_t { ok, error, dropped };
/* The transport's reachability, independent of the session: an authorised session whose socket cannot reach
   Telegram is `connecting` (or `waiting`), never `ready`. Only `ready` means messages can flow. */
enum class ConnectionState : std::uint8_t { waiting, connecting, ready };
/* The outcome of one `ILLMClient::generate` call, by the `core::ErrorCode` it came back with. The client's own
   retries are one request: the caller sees only the final outcome. */
enum class LlmStatus : std::uint8_t { ok, unavailable, timeout, rate_limited, invalid_response };
/* What became of one message the chunked delivery of a reply published, for `reply_chunks_total`: `ok` is a piece
   of the reply, `fallback` the fixed text a stream that failed before its first piece leaves instead, and
   `cancelled` — counted once per turn, whatever it had already sent — a delivery that shutdown ended. Never the
   text: how many pieces a turn sent is its log line's. */
enum class ReplyStatus : std::uint8_t { ok, fallback, cancelled };
/* Why Brain's runner never passed a message on: `lane_full` = `max_waiting_chats` chats already wait and this one is
   not the husband's; `inflight` = `max_inflight` messages are already held. */
enum class BrainDropReason : std::uint8_t { lane_full, inflight };
/* The outcome of one memory-store call; `error` is the failure the store logged and counted. */
enum class MemoryStatus : std::uint8_t { ok, error };
/* The outcome of one `ILLMClient::embed` call. `dimension_mismatch` is named apart from `error` because it is the
   one failure an operator fixes in config, and the counter is how it is noticed at all. */
enum class EmbeddingStatus : std::uint8_t { ok, error, dimension_mismatch };
/* What SQLite refused, for `sqlite_errors_total`: `busy` = locked/busy past the timeout, `schema` = open, migrate
   or corruption, `query` = any other statement failure. */
enum class SqliteErrorKind : std::uint8_t { busy, schema, query };
/* One burst's recall gate, for `recall_gate_total`: `searched` = its last message carried at least
   `kMinInformationalLetters` letters or digits and recall was allowed, `skipped` = it carried fewer. No text or chat
   id becomes a label. */
enum class RecallGateStatus : std::uint8_t { searched, skipped };
/* One recall query's rewrite decision, for `query_rewrite_total`: `ok` = a standalone query was accepted, `fallback` =
   the rewrite failed or its answer was refused and the raw query is embedded, `skipped` = no rewrite ran because the
   gate skipped, the burst's last message was over `kRewriteMaxWords` words or there was no burst. The query, the
   rewrite and the answer never become a label. */
enum class QueryRewriteStatus : std::uint8_t { ok, fallback, skipped };
/* One export record's outcome, for `history_import_records_total`: `imported` = its row is in the store now (a
   re-export colliding on (chat, message) is that same row), `skipped` = it carried nothing to store (a service
   message, a media message with no text, or one before the cursor), `quarantined` = it was malformed, logged with
   its key and reason and left out. */
enum class HistoryImportStatus : std::uint8_t { imported, skipped, quarantined };
/* One reload attempt's outcome, for `config_reload_total`: `applied` = a reloadable key was swapped, `restart_only` =
   the replacement was valid but only keys with no safe apply path changed, `unchanged` = the file was rewritten and
   nothing in it changed, `invalid` = the replacement was refused and the running configuration stays. */
enum class ReloadResult : std::uint8_t { applied, restart_only, unchanged, invalid };
/* The one part of a mood that becomes a label: the state's valence in three bands. The three components reach the
   metric set as gauge values, never as labels, and the chat they belong to reaches it not at all. `error` is never a
   state's band — it is what a proposal the engine refused is counted as, so `mood_updates_total` answers "how often
   did the mood move, and how often did it fail to" in one family. */
enum class MoodLabel : std::uint8_t { sad, neutral, happy, error };

/* Why one reply's mood proposal did or did not move the state, for `mood_proposals_total`: `applied` = the engine
   wrote a new state, `unanswered` = the model call failed, `invalid` = the answer the schema or its bounds refused,
   `unstored` = the store refused the write, `cancelled` = the shutdown token ended the call before it answered. The
   transition itself is `mood_updates_total`'s: this answers why a reply's proposal did or did not become one. */
enum class MoodProposal : std::uint8_t { applied, unanswered, invalid, unstored, cancelled };

/* A contact's standing with her, as the one label the prompt states and a metric counts: `stranger` until she knows him
   — closeness under 0.2 — and otherwise the earn of conduct — `hostile` at a trust of -0.2 or less, `close` once both
   closeness and trust are high, `friendly` on trust alone, `neutral` between. The label is never a stored value: the
   engine derives it from the two numbers, so a row that predates a rule cannot carry a label the rule no longer means.
   The husband is not in this vocabulary: his chat reads as her husband, and no proposal is ever made for it. */
enum class AttitudeLabel : std::uint8_t { stranger, neutral, friendly, close, hostile };

/* Why one reply's attitude proposal did or did not move a contact's standing, for `attitude_proposals_total`: the same
   five outcomes as a mood's, and the transition is `attitude_updates_total`'s. */
enum class AttitudeProposal : std::uint8_t { applied, unanswered, invalid, unstored, cancelled };

/* Why a proactive message was not written. The policy's four, asked by the tick: `disabled` = `proactive.enabled` is
   false, `quiet_hours` = the local clock is inside the shared window, `cooldown` = the chat's last write is inside
   `proactive.cooldown_hours`, `daily_budget` = the chat has used `proactive.daily_budget` for its calendar day. The
   intent's three, asked once the intent is on the bus: `activity` = he wrote moments ago, so the conversation is the
   reply path's to continue, `duplicate` = the text would repeat her own last message, `resource` = the model could not
   answer and an unrequested message takes no fallback. Never a chat id and never the generated text: one reason per
   suppressed occurrence. */
enum class ProactiveSuppression : std::uint8_t {
    disabled,
    quiet_hours,
    cooldown,
    daily_budget,
    activity,
    duplicate,
    resource
};

/* Whether she is available now, the one answer the presence phase's engine gives: `sleeping` = the local clock is
   inside the shared `quiet_hours` window (or the host's zone could not be read, the night being the safe side),
   `chatting` = his last message is younger than `presence.chatting_window_min`, `idle` = neither. There is no `busy`:
   a message from another chat waits for Brain's one lane instead of being a state of hers (`RULE-BRAIN-01`). The
   engine's header carries the definition; the enum lives here because the state is a metric label. */
enum class ActivityState : std::uint8_t { sleeping, idle, chatting };

/* What became of one stored deferred turn, for `turn_deferred_total`: `scheduled` = the sleep gate wrote the row,
   `resumed` = the due tick published the turn that answers it, `superseded` = a newer message of the chat made it
   stale before its due time, `expired` = it waited longer than `presence.deferred_max_age_hours`, `failed` = the
   store refused a write, a read or a delete. The status is the whole vocabulary: a chat id or a text never becomes a
   label. */
enum class DeferredStatus : std::uint8_t { scheduled, resumed, superseded, expired, failed };

/* The bounded vocabulary of the tools, for `tool_calls_total` and `tool_latency_seconds`: one value per tool a build
   ships, `mcp` for every tool an MCP server contributes (one bounded label for a catalog whose names are the server's
   and can change), plus `find_tools` — Brain's own metatool, which it intercepts itself rather than routing to the
   executor — plus `unknown` for a name the registry does not serve. A tool's name, its arguments and its result are
   the model's words and never a label — this list is the registry's own, and it grows in the same commit as the tool
   it names, by appending: a tool's number is what a counter array is indexed by. */
enum class ToolName : std::uint8_t {
    unknown,
    list_chats,
    view_messages_around,
    search_messages,
    search_chats,
    react_with_emoji,
    remember_note,
    search_notes,
    take_photo,
    find_tools,
    record_audio,
    mcp
};
/* `ok` = the call answered; `refused` = the tool declined with a result the model reads and corrects from;
   `error` = the executor answered a code (an unknown name, arguments it could not parse, a deadline, a failure). */
enum class ToolStatus : std::uint8_t { ok, refused, error };

/* What became of one `find_tools` lookup, for `tool_lookup_total`: `ok` = the ranking named at least one tool,
   `empty` = it named none, `fallback` = the index could not be built or the query could not be embedded. Both
   non-`ok` statuses expose the whole catalog instead, because retrieval is enrichment: a lookup that cannot rank
   must still leave the model somewhere to go. */
enum class ToolLookupStatus : std::uint8_t { ok, empty, fallback };

/* What became of one message carrying media, for `media_received_total`: `accepted` = the filter let it through and it
   was published (a voice note the speech phase transcribes, an image the seeing phase describes), `dropped` = the
   filter refused it — one of the reasons `DropReason` names in the log, RULE-CHAT-06's non-text, RULE-CHAT-13's or
   RULE-CHAT-14's caps. The kind is the channel's own `MediaKind`: a kind it names but no phase reads is dropped as
   non-text and counted under that kind. */
enum class MediaStatus : std::uint8_t { accepted, dropped };

/* What became of one transcription request, for `transcription_requests_total`: `ok` = a transcript came back, `error` =
   no HTTP response, a non-2xx status or a body this client could not read, `timeout` = the adapter's 20-second deadline
   ended the call. A cache hit moves no series at all — the point of the cache is that no request is made. */
enum class TranscriptionStatus : std::uint8_t { ok, error, timeout };

/* What became of one description request, for `vision_requests_total`: `ok` = a description came back, `error` = no
   HTTP response, a non-2xx status or a body this client could not read, `timeout` = the adapter's 30-second deadline
   ended the call. A cache hit moves no series at all, and neither does an image refused before any request. */
enum class VisionStatus : std::uint8_t { ok, error, timeout };

/* What became of one synthesis request, for `tts_requests_total`: `ok` = a voice note came out of the encoder, `error` =
   no connection, a frame this client could not read, the service's error event, audio of a shape it does not take, or
   a container that failed its check, `timeout` = the adapter's 120-second deadline ended a read. A request refused
   before any connection moves no series at all, and neither does a cache hit. */
enum class TtsStatus : std::uint8_t { ok, error, timeout };

/* The outcome of one `IImageGenerator::generate` call, for `image_generation_total`: `ok` is a picture, and the
   other three are the codes the adapter answers with — the job failed (`comfy_job_fail`), ComfyUI finished it but its
   output was not taken (`comfy_output_invalid`), or it outlived its deadline (`external_timeout`). A call that
   shutdown cancelled throws instead and moves none of them. Never the prompt, the workflow or the bytes. */
enum class ImageGenerationStatus : std::uint8_t { ok, job_fail, output_invalid, timeout };
/* What kind of generated media left the process for Telegram, for `generated_media_bytes`: one value per phase that
   sends generated media — `image` is a photo, `audio` a synthesized voice note — and it grows in the same commit as
   the phase that names it. */
enum class GeneratedMediaKind : std::uint8_t { image, audio };
/* What became of one `IWebContentSource::fetch` call, for `web_fetch_total`: `ok` is at least one document, `rejected`
   a page the address rule, a redirect off HTTPS or one of the two caps refused whole (`web_content_rejected`),
   `error` a fetch that got no usable answer — no response, a status outside 2xx, a redirect chain that would not end
   — and `timeout` one the `web.fetch_timeout_sec` deadline ended. An address refused before any request is counted
   too: it is the operator's or the model's, and the counter is how a wrong feed is noticed. Never the address. */
enum class WebFetchStatus : std::uint8_t { ok, rejected, error, timeout };
/* What became of one document the poll offered the store, for `web_items_total`: `stored` is a new row — an address
   never seen, or a changed excerpt outside the dedup window — and a published `WebContentEvent`; `duplicate` is a
   repeat the store already holds, inside `web.dedup_minutes` or with the same excerpt under that address, which
   stores nothing and publishes nothing; `error` is a store refusal, after which the poll goes on at its next
   interval. Never the address or the title. */
enum class WebItemStatus : std::uint8_t { stored, duplicate, error };

/* The spelling of a transcription's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view transcription_status_name(TranscriptionStatus status) noexcept {
    switch (status) {
    case TranscriptionStatus::ok:
        return "ok";
    case TranscriptionStatus::error:
        return "error";
    case TranscriptionStatus::timeout:
        return "timeout";
    }
    return "error";
}

/* The spelling of a description's outcome in the metric set and in the log: the same three words as a
   transcription's. */
[[nodiscard]] constexpr std::string_view vision_status_name(VisionStatus status) noexcept {
    switch (status) {
    case VisionStatus::ok:
        return "ok";
    case VisionStatus::error:
        return "error";
    case VisionStatus::timeout:
        return "timeout";
    }
    return "error";
}

/* The spelling of a synthesis's outcome in the metric set and in the log: the same three words as a
   transcription's. */
[[nodiscard]] constexpr std::string_view tts_status_name(TtsStatus status) noexcept {
    switch (status) {
    case TtsStatus::ok:
        return "ok";
    case TtsStatus::error:
        return "error";
    case TtsStatus::timeout:
        return "timeout";
    }
    return "error";
}

/* The spelling of an image generation's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view image_generation_status_name(ImageGenerationStatus status) noexcept {
    switch (status) {
    case ImageGenerationStatus::ok:
        return "ok";
    case ImageGenerationStatus::job_fail:
        return "job_fail";
    case ImageGenerationStatus::output_invalid:
        return "output_invalid";
    case ImageGenerationStatus::timeout:
        return "timeout";
    }
    return "job_fail";
}

/* The spelling of a web fetch's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view web_fetch_status_name(WebFetchStatus status) noexcept {
    switch (status) {
    case WebFetchStatus::ok:
        return "ok";
    case WebFetchStatus::rejected:
        return "rejected";
    case WebFetchStatus::error:
        return "error";
    case WebFetchStatus::timeout:
        return "timeout";
    }
    return "error";
}

/* The spelling of a polled document's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view web_item_status_name(WebItemStatus status) noexcept {
    switch (status) {
    case WebItemStatus::stored:
        return "stored";
    case WebItemStatus::duplicate:
        return "duplicate";
    case WebItemStatus::error:
        return "error";
    }
    return "error";
}

/* The spelling of a generated medium's kind in the metric set, the one table it is read by. */
[[nodiscard]] constexpr std::string_view generated_media_kind_name(GeneratedMediaKind kind) noexcept {
    switch (kind) {
    case GeneratedMediaKind::image:
        return "image";
    case GeneratedMediaKind::audio:
        return "audio";
    }
    return "image";
}

/* The spelling of a tool in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view tool_name(ToolName tool) noexcept {
    switch (tool) {
    case ToolName::unknown:
        return "unknown";
    case ToolName::list_chats:
        return "list_chats";
    case ToolName::view_messages_around:
        return "view_messages_around";
    case ToolName::search_messages:
        return "search_messages";
    case ToolName::search_chats:
        return "search_chats";
    case ToolName::react_with_emoji:
        return "react_with_emoji";
    case ToolName::remember_note:
        return "remember_note";
    case ToolName::search_notes:
        return "search_notes";
    case ToolName::take_photo:
        return "take_photo";
    case ToolName::record_audio:
        return "record_audio";
    case ToolName::find_tools:
        return "find_tools";
    case ToolName::mcp:
        return "mcp";
    }
    return "unknown";
}

/* The spelling of a lookup's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view tool_lookup_status_name(ToolLookupStatus status) noexcept {
    switch (status) {
    case ToolLookupStatus::ok:
        return "ok";
    case ToolLookupStatus::empty:
        return "empty";
    case ToolLookupStatus::fallback:
        return "fallback";
    }
    return "fallback";
}

/* The spelling of a call's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view tool_status_name(ToolStatus status) noexcept {
    switch (status) {
    case ToolStatus::ok:
        return "ok";
    case ToolStatus::refused:
        return "refused";
    case ToolStatus::error:
        return "error";
    }
    return "error";
}

/* The spelling of a mood label in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view mood_label_name(MoodLabel label) noexcept {
    switch (label) {
    case MoodLabel::sad:
        return "sad";
    case MoodLabel::neutral:
        return "neutral";
    case MoodLabel::happy:
        return "happy";
    case MoodLabel::error:
        return "error";
    }
    return "neutral";
}

/* The spelling of a mood proposal's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view mood_proposal_name(MoodProposal outcome) noexcept {
    switch (outcome) {
    case MoodProposal::applied:
        return "applied";
    case MoodProposal::unanswered:
        return "unanswered";
    case MoodProposal::invalid:
        return "invalid";
    case MoodProposal::unstored:
        return "unstored";
    case MoodProposal::cancelled:
        return "cancelled";
    }
    return "invalid";
}

/* The spelling of a contact's standing in the prompt line, the metric set and the log, the one table all three use. */
[[nodiscard]] constexpr std::string_view attitude_label_name(AttitudeLabel label) noexcept {
    switch (label) {
    case AttitudeLabel::stranger:
        return "stranger";
    case AttitudeLabel::neutral:
        return "neutral";
    case AttitudeLabel::friendly:
        return "friendly";
    case AttitudeLabel::close:
        return "close";
    case AttitudeLabel::hostile:
        return "hostile";
    }
    return "stranger";
}

/* The spelling of an attitude proposal's outcome in the metric set and in the log, the same five words as a mood's. */
[[nodiscard]] constexpr std::string_view attitude_proposal_name(AttitudeProposal outcome) noexcept {
    switch (outcome) {
    case AttitudeProposal::applied:
        return "applied";
    case AttitudeProposal::unanswered:
        return "unanswered";
    case AttitudeProposal::invalid:
        return "invalid";
    case AttitudeProposal::unstored:
        return "unstored";
    case AttitudeProposal::cancelled:
        return "cancelled";
    }
    return "invalid";
}

/* The one mapping both embedding callers report with: the client's code to the metric's bounded label. */
[[nodiscard]] constexpr EmbeddingStatus embedding_status(ErrorCode code) noexcept {
    return code == ErrorCode::embedding_dimension_mismatch ? EmbeddingStatus::dimension_mismatch
                                                           : EmbeddingStatus::error;
}

/* The one mapping the image generator reports with: the code it answered with to the metric's bounded label. */
[[nodiscard]] constexpr ImageGenerationStatus image_generation_status(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::success:
        return ImageGenerationStatus::ok;
    case ErrorCode::comfy_output_invalid:
        return ImageGenerationStatus::output_invalid;
    case ErrorCode::external_timeout:
        return ImageGenerationStatus::timeout;
    default:
        return ImageGenerationStatus::job_fail;
    }
}

/* The spelling of a suppression in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view proactive_suppression_name(ProactiveSuppression reason) noexcept {
    switch (reason) {
    case ProactiveSuppression::disabled:
        return "disabled";
    case ProactiveSuppression::quiet_hours:
        return "quiet_hours";
    case ProactiveSuppression::cooldown:
        return "cooldown";
    case ProactiveSuppression::daily_budget:
        return "daily_budget";
    case ProactiveSuppression::activity:
        return "activity";
    case ProactiveSuppression::duplicate:
        return "duplicate";
    case ProactiveSuppression::resource:
        return "resource";
    }
    return "disabled";
}

/* The spelling of a reply piece's outcome in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view reply_status_name(ReplyStatus status) noexcept {
    switch (status) {
    case ReplyStatus::ok:
        return "ok";
    case ReplyStatus::fallback:
        return "fallback";
    case ReplyStatus::cancelled:
        return "cancelled";
    }
    return "ok";
}

/* The spelling of an activity state in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view activity_state_name(ActivityState state) noexcept {
    switch (state) {
    case ActivityState::sleeping:
        return "sleeping";
    case ActivityState::idle:
        return "idle";
    case ActivityState::chatting:
        return "chatting";
    }
    return "idle";
}

/* The spelling of a deferred status in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view deferred_status_name(DeferredStatus status) noexcept {
    switch (status) {
    case DeferredStatus::scheduled:
        return "scheduled";
    case DeferredStatus::resumed:
        return "resumed";
    case DeferredStatus::superseded:
        return "superseded";
    case DeferredStatus::expired:
        return "expired";
    case DeferredStatus::failed:
        return "failed";
    }
    return "failed";
}

} // namespace aw::smlq_sfw::core

#endif // CORE_TELEMETRY_LABELS_HPP
