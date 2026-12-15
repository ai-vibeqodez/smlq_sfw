/** @file itelemetry.hpp ITelemetry, the metrics and health contract a domain reports through: the label values it
    takes are the enums of labels.hpp, every method is a no-op by default so the base class doubles as the disabled
    implementation, and an implementation must be thread-safe — calls arrive from the TDLib receive thread and from
    coroutine threads. */

#ifndef CORE_TELEMETRY_ITELEMETRY_HPP
#define CORE_TELEMETRY_ITELEMETRY_HPP

#include "core/mcp/mcp.hpp"
#include "core/telemetry/labels.hpp"
#include "core/types.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace aw::smlq_sfw::core {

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
    /* Every migration of this build ran: the composition root reports it once the stores are open, and readiness
       waits on it. A build that never reports it is not ready, which is the state a failed migration leaves. */
    virtual void set_migrations_complete() {}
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
    /* One synthesis request, by what became of it: the speech path's counter, for the same reason hearing has one —
       a failed synthesis leaves no voice note at all. A request refused before any connection is not counted. */
    virtual void tts_request(TtsStatus /*status*/) {}
    /* The synthesis alone — connection, speech and encoding — from the call to the container; a cache hit is no
       call. */
    virtual void observe_tts_latency(std::chrono::duration<double> /*elapsed*/) {}
    /* One request answered from the speech cache: a note that was synthesized before, read back and not made again. A
        hit is no request, so it moves `tts_request` and the latency by nothing and this counter alone. */
    virtual void tts_cache_hit() {}
    /* The bytes the speech cache holds on disk right now: reported by the store after every note it keeps, evicts or
        drops, and once when it reads what a previous run left. */
    virtual void set_tts_cache_bytes(std::size_t /*bytes*/) {}
    /* One fetch the web source answered, by what became of it: `ok` is at least one document, `rejected` a page the
       address rule or one of the two caps refused whole, `error` a fetch with no usable answer and `timeout` one its
       deadline ended. An address refused before any request is counted too — it is the operator's or the model's — but
       moves no latency. The address, the page and the title never reach a metric. */
    virtual void web_fetch(WebFetchStatus /*status*/) {}
    /* The fetch's whole time, redirects included, for every call that reached the transport; an address refused
       before one reports nothing here. */
    virtual void observe_web_fetch_latency(std::chrono::duration<double> /*elapsed*/) {}
    /* The body bytes this process read from the web, by the size of each 2xx answer it took; a refused or a failed
       fetch adds nothing. */
    virtual void web_bytes(std::uint64_t /*bytes*/) {}
    /* One document the poll offered the store, by what became of it: a new row and a published event, a repeat the
       dedup window or an unchanged excerpt refused, or a store refusal. The address and the title never reach a
       metric. */
    virtual void web_item(WebItemStatus /*status*/) {}
    /* `ok` also stamps the last-sent time. */
    virtual void message_sent(SendStatus /*status*/) {}
    /* Brain handling time: message received -> reply published. */
    virtual void observe_processing(std::chrono::duration<double> /*elapsed*/) {}
    /* `ok` also stamps the last-ok time. */
    virtual void llm_request(LlmStatus /*status*/) {}
    /* One provider's outcome in an ordered chat or embedding list. The provider name is the configured, bounded
       [a-z0-9-] label; the api_key, endpoint, model and any prompt never reach a label. Retries stay inside one
       provider and therefore do not increment this family. */
    virtual void llm_provider_request(std::string_view /*provider*/, ProviderStatus /*status*/) {}
    /* The tokens a successful provider call reported, added to `llm_provider_tokens_total{provider}` once per call:
       prompt and completion for a chat call, the embedding's prompt tokens for an embedding call. No prompt, answer,
       key or endpoint is part of it. */
    virtual void llm_provider_tokens(std::string_view /*provider*/, std::int64_t /*tokens*/) {}
    /* One provider skipped before any attempt, by the configured name and the cap that refused it. */
    virtual void llm_provider_skipped(std::string_view /*provider*/, ProviderSkipReason /*reason*/) {}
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
    /* One call the scope guard refused before a provider ran, by its bounded label: the argument's value — a chat or
       a user id — is never a label, and the call is counted by `tool_call` as refused beside this series. */
    virtual void tool_scope_refused(ToolName /*tool*/) {}
    /* One management operation the channel's one gate answered, by the operation's bounded label and its outcome: the
       target's id and the command's arguments are never labels. A replay of a recorded key moves nothing — the operation
       ran once — and a confirmation's first call is `refused`. */
    virtual void management_op(ManagementOp /*op*/, ManagementStatus /*status*/) {}
    /* The operation's own time, from the claim to its answer: the Telegram call and not the two store calls around it.
       A refused, denied or replayed call reports nothing here. */
    virtual void observe_management_op(ManagementOp /*op*/, std::chrono::duration<double> /*elapsed*/) {}
    /* One management call refused because the sender was not the owner: the count answers "how often did somebody try",
       and no id, text or operation is a way to tell who. */
    virtual void permission_denied() {}
    /* One TDLib flood wait the channel honoured: the server named a delay and the operation was not sent again before
       it ended. The delay's length is the server's and is never a label. */
    virtual void flood_wait() {}
    /* The bytes one management transfer moved, by its direction: an upload's file counted once when Telegram took it
       and a download's bytes once the caller has them. A refused or failed transfer moves nothing here, and the file's
       path, its kind and its handle are never a label. */
    virtual void media_transfer(MediaTransferDirection /*direction*/, std::uint64_t /*bytes*/) {}
    /* One membership change the account applied — a join, a leave, or a group or a channel it created — counted once by the
       operation that performed it. A refused, denied, failed or replayed call moves nothing, and the chat, the title and
       the members are never a label. */
    virtual void group_membership_change() {}
    /* The confirmation nonces the store swept because they lapsed unused — the count is its answer to the open that
       swept them. A nonce nobody repeats is never consumed, so the sweep is the one moment its expiry is visible at
       all; no nonce, operation or target is a label. */
    virtual void confirmation_expired(std::size_t /*swept*/) {}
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
    /* One `find_tools` lookup, by what its ranking produced: the intent, the mood and the query text never reach a
       label, and `find_tools` itself is counted by `tool_call` like any other call this build answers. */
    virtual void tool_lookup(ToolLookupStatus /*status*/) {}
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
    /* One burst's recall gate decision: `searched` when its last message carried enough letters or digits, `skipped`
       when it did not. No text or id becomes a label. */
    virtual void recall_gate(RecallGateStatus /*status*/) {}
    /* One recall query's rewrite decision: `ok` when a standalone query was accepted, `fallback` when the rewrite
       failed or its answer was refused and the raw query is embedded, `skipped` when no rewrite ran. No query text or
       answer becomes a label. */
    virtual void query_rewrite(QueryRewriteStatus /*status*/) {}
    /* One recall rerank stage, by its outcome: ok when the candidates were reordered, disabled when no call ran (the
       endpoint is unset or fewer than two candidates), error when the call failed or its answer was refused. The
       query, candidates and scores never become labels. */
    virtual void rerank_request(RerankStatus /*status*/) {}
    /* The rerank call alone: the query embedding and the cosine search excluded, and no observation for a disabled
       stage or fewer than two candidates. */
    virtual void observe_rerank_latency(std::chrono::duration<double> /*elapsed*/) {}
    /* The best hit's cosine similarity on a successful recall search with at least one hit; no hit reports none. */
    virtual void observe_memory_search_top_score(double /*score*/) {}
    /* The web chunk search itself, the query embedding excluded — it reuses the recall query's, so no embedding is
       reported for it. */
    virtual void observe_web_search(std::chrono::duration<double> /*elapsed*/) {}
    /* Hits one successful web search returned: 0 is a real answer — nothing stored matches the turn — and the
       turn then falls back to the newest documents. A failed search reports nothing here. */
    virtual void web_search_hits(std::size_t /*hits*/) {}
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
    /* One contact-attitude update by the label the standing is in; a refused proposal never reaches the engine and
       moves `attitude_proposals_total` instead. The two numbers and the chat never reach a metric. */
    virtual void attitude_update(AttitudeLabel /*label*/) {}
    /* One reply's attitude proposal, by what became of it: why a contact's standing moved, or why it did not. The
       proposal's numbers and the exchange it read never reach a metric. */
    virtual void attitude_proposal(AttitudeProposal /*outcome*/) {}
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
    /* The configured MCP servers the client holds, the count in one state per transport now: the series exist for
       both transports and all three states. The server name is a log field only and never a label. */
    virtual void set_mcp_servers(McpTransport /*transport*/, McpServerState /*state*/, std::size_t /*count*/) {}
    /* One MCP tool call, by what became of it: an answer is `ok` (the server's own isError result included — the call
       itself answered), a deadline `timeout`, a tool the server's last list did not name `unknown_tool`, and every
       other failure `error`. Never the tool's arguments or result. */
    virtual void mcp_tool_call(McpCallStatus /*status*/) {}
    /* The call's whole time, from the request to its answer or failure; a call refused before any request reports
       none. */
    virtual void observe_mcp_tool_latency(std::chrono::duration<double> /*elapsed*/) {}
    /* The MCP tools in the catalog now: the ones the last merge registered, and zero before the first server answers
       or after every server is down. The server and tool names are log fields only. */
    virtual void set_mcp_tools_discovered(std::size_t /*tools*/) {}
    /* One listed MCP tool the catalog refused, by the bound or rule that refused it: `name`, `schema` or `bound`.
       Never the server's or the tool's text. */
    virtual void mcp_tool_rejected(McpToolRejectReason /*reason*/) {}
    /* One accepted message from a chat: the gauge counts distinct chats with one in the last 24 hours, never the
       id — no chat or user id becomes a label. */
    virtual void chat_active(ChatId /*chat_id*/) {}
    /* One handler exception crossed the bus: the moment is already one `Error` line, and the counter says it keeps
       happening. No event, handler or payload is a label. */
    virtual void bus_handler_failure() {}
    /* The bytes the conversation database occupies on disk, its file and WAL together, refreshed by the storage
       sampler. The path is never a label. */
    virtual void set_storage_bytes(std::uint64_t /*bytes*/) {}
    /* Unix time of the newest verified backup the storage sampler can see, 0 = none; the dashboard subtracts it from
       `time()` to show the backup's age. No path or filename is a label. */
    virtual void set_backup_last_success(Timestamp /*at*/) {}
};

} // namespace aw::smlq_sfw::core

#endif // CORE_TELEMETRY_ITELEMETRY_HPP
