/** @file itelemetry.hpp ITelemetry, the metrics and health contract a domain reports through: label values are
    enums, because the label set is bounded at compile time and may carry no chat or user id, every method is a
    no-op by default so the base class doubles as the disabled implementation, and an implementation must be
    thread-safe — calls arrive from the TDLib receive thread and from coroutine threads. */

#ifndef CORE_TELEMETRY_ITELEMETRY_HPP
#define CORE_TELEMETRY_ITELEMETRY_HPP

#include "core/channel/message.hpp"
#include "core/error.hpp"
#include "core/types.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace aw::smlq_sfw::core {

/* Label values are enums, never strings: the label set is bounded at compile time and can not carry chat or
   user ids. `accepted` = published to the bus, `filtered` = dropped by allowlist/dedupe/rate limit/empty text. */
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
   ships, plus `unknown` for a name the registry does not serve. A tool's name, its arguments and its result are the
   model's words and never a label — this list is the registry's own, and it grows in the same commit as the tool it
   names. */
enum class ToolName : std::uint8_t {
    unknown,
    list_chats,
    view_messages_around,
    search_messages,
    search_chats,
    react_with_emoji
};
/* `ok` = the call answered; `refused` = the tool declined with a result the model reads and corrects from;
   `error` = the executor answered a code (an unknown name, arguments it could not parse, a deadline, a failure). */
enum class ToolStatus : std::uint8_t { ok, refused, error };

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

/* The outcome of one `IImageGenerator::generate` call, for `image_generation_total`: `ok` is a picture, and the
   other three are the codes the adapter answers with — the job failed (`comfy_job_fail`), ComfyUI finished it but its
   output was not taken (`comfy_output_invalid`), or it outlived its deadline (`external_timeout`). A call that
   shutdown cancelled throws instead and moves none of them. Never the prompt, the workflow or the bytes. */
enum class ImageGenerationStatus : std::uint8_t { ok, job_fail, output_invalid, timeout };
/* What kind of generated media left the process for Telegram, for `generated_media_bytes`: one value per phase that
   sends generated media — `image` is a photo — and it grows in the same commit as the phase that names it. */
enum class GeneratedMediaKind : std::uint8_t { image };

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

/* The spelling of a generated medium's kind in the metric set, the one table it is read by. */
[[nodiscard]] constexpr std::string_view generated_media_kind_name(GeneratedMediaKind kind) noexcept {
    switch (kind) {
    case GeneratedMediaKind::image:
        return "image";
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
    }
    return "unknown";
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

/**
 * Domains report health and metrics through this interface; telemetry implements it. Every method is a no-op by
 * default, so the base class doubles as the "telemetry disabled" implementation and tests need no fake.
 * Implementations must be thread-safe: calls arrive from the TDLib receive thread and coroutine threads.
 */
class ITelemetry {
public:
    ITelemetry() = default;
    virtual ~ITelemetry() = default;
    ITelemetry(const ITelemetry&) = delete;
    ITelemetry& operator=(const ITelemetry&) = delete;

    virtual void set_authorized(bool /*authorized*/) {}
    virtual void set_connection_state(ConnectionState /*state*/) {}
    /* `accepted` also stamps the last-received time. */
    virtual void message_received(ReceiveStatus /*status*/) {}
    /* One message carrying media, by the kind it carried and what the filter did with it. Both labels are enums: a
       file id, a path, a size and a duration are never a series. */
    virtual void media_received(channel::MediaKind /*kind*/, MediaStatus /*status*/) {}
    /* One transcription request, by what became of it: the counter is how an unavailable or a slow speech service is
       noticed, since a dropped note makes no reply at all. */
    virtual void transcription_request(TranscriptionStatus /*status*/) {}
    /* The transcription call alone: the adapter's retry included, the cache hit excluded (there is no call). */
    virtual void observe_transcription_latency(std::chrono::duration<double> /*elapsed*/) {}
    /* One description request, by what became of it: the seeing path's own counter, for the same reason hearing has
       one — a failed description leaves no answer to the image at all. */
    virtual void vision_request(VisionStatus /*status*/) {}
    /* The description call alone: the adapter's retry included, the cache hit excluded. */
    virtual void observe_vision_latency(std::chrono::duration<double> /*elapsed*/) {}
    /* `ok` also stamps the last-sent time. */
    virtual void message_sent(SendStatus /*status*/) {}
    /* Brain handling time: message received -> reply published. */
    virtual void observe_processing(std::chrono::duration<double> /*elapsed*/) {}
    /* `ok` also stamps the last-ok time. */
    virtual void llm_request(LlmStatus /*status*/) {}
    /* The generate call alone: typing indicator and presence pause excluded, the client's retries included. */
    virtual void observe_llm_generation(std::chrono::duration<double> /*elapsed*/) {}
    /* Time from the start of a streamed completion to its first text delta — the wait a streamed reply saves —
       reported once by the caller that streamed, on its own clock; a stream that failed before any text reports
       nothing here. */
    virtual void observe_llm_first_token(std::chrono::duration<double> /*elapsed*/) {}
    /* One streamed reply that failed, whatever code it failed with — a deadline, a broken stream, a refused answer. */
    virtual void reply_stream_failure() {}
    /* One message the chunked delivery published, by what it was: a piece of the reply, the fallback a failed
       stream left, or — once per turn — a delivery that shutdown ended. Only a turn that delivers in pieces moves
       it; the single message of a reply sent whole is `message_sent`'s alone. */
    virtual void reply_chunk(ReplyStatus /*status*/) {}
    /* One turn's tool loop: how many generations it made. One is a plain reply, so the histogram says how often the
       model asked for work and whether the loop's round bound was reached. */
    virtual void observe_tool_rounds(std::size_t /*rounds*/) {}
    /* One tool call the executor ran, by the tool's bounded label and its outcome — never the name the model wrote,
       its arguments or its result. */
    virtual void tool_call(ToolName /*tool*/, ToolStatus /*status*/) {}
    /* The same call's time, from the gate to the answer: the registry's label and nothing else. */
    virtual void observe_tool_execution(ToolName /*tool*/, std::chrono::duration<double> /*elapsed*/) {}
    /* One image-generation request, by what became of it: a picture, a failed job, an output not taken or a job past
       its deadline. The counter is how an unavailable image service or a refused template is noticed at all. */
    virtual void image_generation(ImageGenerationStatus /*status*/) {}
    /* The request's whole time, from the call to the picture or to its refusal — its wait for a turn included. */
    virtual void observe_image_job(std::chrono::duration<double> /*elapsed*/) {}
    /* Requests waiting for the generator's one job and its hourly budget: the queue's depth, not the jobs in it. */
    virtual void set_image_queue_depth(std::size_t /*waiting*/) {}
    /* Generated media that left the process for Telegram, by its kind: the bytes, counted once by the component that
       sends them — a picture that is generated and never sent is not in this series. */
    virtual void generated_media_bytes(GeneratedMediaKind /*kind*/, std::uint64_t /*bytes*/) {}
    /* Chats waiting for Brain's one lane: the waiting batches, not the messages in them. */
    virtual void set_waiting_chats(std::size_t /*chats*/) {}
    /* One message the runner dropped; the reason names the bound that refused it. */
    virtual void brain_message_dropped(BrainDropReason /*reason*/) {}
    /* One `IMemoryStore` call, by its outcome; the store reports after it logged the failure. */
    virtual void memory_save(MemoryStatus /*status*/) {}
    virtual void memory_read(MemoryStatus /*status*/) {}
    virtual void memory_delete(MemoryStatus /*status*/) {}
    /* One SQLite refusal, by what it was; the count and the `Error` line name the same event. */
    virtual void sqlite_error(SqliteErrorKind /*kind*/) {}
    /* One embedding call, wherever it came from: the reply path's query or the writer's stored message. */
    virtual void embedding_request(EmbeddingStatus /*status*/) {}
    /* The semantic search itself, the query embedding excluded. */
    virtual void observe_memory_search(std::chrono::duration<double> /*elapsed*/) {}
    /* Hits one successful semantic search returned: 0 is a real answer, a failed search reports nothing here. */
    virtual void memory_search_hits(std::size_t /*hits*/) {}
    /* One fact the extraction stored, so three accepted facts move the counter by three. */
    virtual void facts_written() {}
    /* One extraction that stored nothing: a failed call, or an answer the schema or its bounds refused. */
    virtual void facts_rejected() {}
    /* How many facts a reply prompt carried, counted after the section's own cut — zero is the ordinary case. */
    virtual void facts_used(std::size_t /*facts*/) {}
    /* One record of a history import, by what happened to it. */
    virtual void history_import_record(HistoryImportStatus /*status*/) {}
    /* One batch of an import committed: one transaction's rows and the cursor that covers them. */
    virtual void history_import_batch() {}
    /* The approved profile version a reply was built on; 0 is the fallback persona, no profile at all. A bounded
       integer, so it can be a label: approvals are rare and the series count follows them. */
    virtual void personality_profile_load(std::int64_t /*version*/) {}
    /* How many items one redaction pass removed, counted by the pass and never by kind: the removed text itself
       never leaves the redactor. */
    virtual void personality_redaction(std::size_t /*removed*/) {}
    /* The profile the reply path currently holds: its version (`0` with no profile, the fallback persona), how many
       examples it carries and the instant the operator approved it — the identity a dashboard names, never the
       persona's text. */
    virtual void set_personality_profile(std::int64_t /*version*/, std::size_t /*examples*/,
                                         Timestamp /*approved_at*/) {}
    /* One attempt to apply the edited configuration file to the running process, by what became of it. */
    virtual void config_reload(ReloadResult /*result*/) {}
    /* Whether the configuration file is watched right now: 1 while the watcher runs, 0 when no watch could be made
       or the one it had was lost — the state in which every setting is restart-only. */
    virtual void set_config_watch(bool /*watching*/) {}
    /* One change the watch reported for the configuration file; the implementation stamps the last-change time, and
       the counter is what the run saw since it started. */
    virtual void config_watch_change() {}
    /* One mood update by the label it left — or `error` for a proposal the handler refused before it reached the
       engine; the band is the only part of a state that becomes a label. */
    virtual void mood_update(MoodLabel /*label*/) {}
    /* One read of a chat's mood state, the load an update performs included. */
    virtual void mood_state_load() {}
    /* One reply's mood proposal, by what became of it: why the state moved, or why it did not. The proposal's numbers
       and the burst it read never reach a metric. */
    virtual void mood_proposal(MoodProposal /*outcome*/) {}
    /* The state the last reply loaded or updated, as three gauges and one 1/0 series per band: the chat stays off the
       metric set, so this is the conversation the bot serves. */
    virtual void set_mood(MoodLabel /*band*/, double /*valence*/, double /*arousal*/, double /*energy*/) {}
    /* One proactive tick: the policy was asked, whatever the answer. */
    virtual void proactive_attempt() {}
    /* One tick the policy refused, by the bound that refused it. */
    virtual void proactive_suppressed(ProactiveSuppression /*reason*/) {}
    /* One proactive message a turn published: the intent became a `SendMessageCommand`. */
    virtual void proactive_sent() {}
    /* One answer of the activity engine, by the state it answered: the state the polite gate and the proactive policy
       both read, so the series says how often each of the three was the situation. */
    virtual void activity_state(ActivityState /*state*/) {}
    /* One stored deferred turn, by what became of it; the once-per-row count is the row's own story, so scheduled
       minus resumed, superseded and expired is what is still waiting. */
    virtual void turn_deferred(DeferredStatus /*status*/) {}
    /* How many messages wait in the deferred queue after a schedule tick read it. */
    virtual void set_deferred_pending(std::size_t /*turns*/) {}
};

} // namespace aw::smlq_sfw::core

#endif // CORE_TELEMETRY_ITELEMETRY_HPP
