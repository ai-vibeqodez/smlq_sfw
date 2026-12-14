/** @file tg_channel_impl.hpp class TgChannel declared once — private to src/, named nowhere else, reached only
    through make_channel */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_TG_CHANNEL_IMPL_HPP
#define CHANNEL_TG_SRC_TG_CHANNEL_IMPL_HPP

#include "inbound/inbound_policy.hpp"
#include "management/channel_management.hpp"
#include "queries/channel_queries.hpp"
#include "requests/inflight_sends.hpp"
#include "limits/outbound_limiter.hpp"
#include "auth/prompt_thread.hpp"
#include "requests/request_tracker.hpp"
#include "inbound/roster.hpp"
#include "inbound/seen_messages.hpp"
#include "limits/sender_limiter.hpp"
#include "outbound/outbound_photo.hpp"
#include "outbound/outbound_voice.hpp"
#include "channel/tg_channel_factory.hpp"

#include "core/channel/ichannel.hpp"
#include "core/config.hpp"
#include "core/storage/audit_store.hpp"
#include "core/error.hpp"
#include "core/telemetry/itelemetry.hpp"

#include "platform/secret_string.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/event_bus.hpp>
#include <td/telegram/td_api.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace aw::smlq_sfw::channel_tg {

namespace td_api = ::td::td_api;

/* The session: the lifecycle state machine, the receive loop, the authorization flow, the proxy and the session key,
   the dispatcher, and the send path — everything that genuinely shares one thread and a handful of atomics. Declared
   once here and defined across its translation units, each a cohesive part of it:
   tg_channel.cpp (the lifecycle and its subscriptions), tg_channel_loop.cpp (open() and the receive loop with its
   connect windows and bounded shutdown), tg_channel_client.cpp (the client snapshot and the terminal, authorization
   and bucket marks), tg_channel_auth.cpp (what TDLib volunteers and asks for until the session is ready: the update
   dispatcher and the login), tg_channel_traffic.cpp (the send path and the inbound messages), tg_channel_media.cpp
   (what a message carries beyond text), tg_channel_photo.cpp (a photo command: its file checked, then sent),
   tg_channel_voice.cpp (a voice note: written to the session's outbox, sent, its file removed at the outcome),
   tg_channel_responses.cpp (what an answer becomes: a query's is handed over, every other applied),
   tg_channel_queries.cpp (the read side's requests) and
   tg_channel_factory.cpp (the production factories and the console sources).
   Private to the module: reachable only through make_channel (tg_channel_factory.hpp), never named outside src/. */
class TgChannel : public core::channel::IChannel {
public:
    /* `audit_store` is the owner-command half's only database seam (RULE-ACCESS-08): given one, the session also answers
       contact operations through the confirmation gate, and without one it has no management half. */
    TgChannel(std::shared_ptr<aw::tobus::IEventBus> bus, core::TelegramConfig config,
              std::shared_ptr<core::ITelemetry> telemetry, qr_renderer_fn qr_renderer, auth_input_fn auth_input,
              td_client_fn td_client_factory, steady_clock_fn clock, trace_id_fn trace_id,
              std::chrono::milliseconds shutdown_step_timeout, core::MediaConfig media,
              std::shared_ptr<core::IAuditStore> audit_store);

    /* Ensures threads are stopped if stop() was not called. */
    ~TgChannel() override;

    /* Single-shot: a channel starts once and is not restartable after stop(), because TDLib needs a fresh client for
       that. Repeated or concurrent calls are still safe: a repeated call is a logged no-op, and a stop() that arrives
       while start() is still building the client waits for it, so the channel never keeps running after stop()
       returned. A start() that throws closes what it opened, returns to idle and rethrows: idle means nothing runs,
       so the stop() that follows joins at once instead of waiting for a start that will not complete. */
    aw::tpl::threading::tasks::Task<void> start() override;

    /* The composition root's first shutdown step. Inbound traffic ends here; outbound goes on, because the root
       stops the consumers next and drains the bus, and the commands that delivers must still reach TDLib. */
    void stop_accepting() override;

    /* The composition root's last shutdown step, called after it drained the bus: no command delivery is in flight,
       and the channel never drains a bus it does not own. What remains is the receive loop's, started by closing_:
       it settles the sends still pending, sends TDLib's close and keeps receiving until TDLib confirms it, each
       within shutdown_step_timeout_, and only then is the client destroyed here — never implicitly, never after
       the log is shut down. The join is bounded by those two budgets. The orderly fact for consumers,
       ChannelStoppedEvent, is the last thing the teardown does: `stopped` is published to the lifecycle only after
       it, so a second concurrent stop() waits for the whole teardown rather than returning into a channel still
       tearing itself down. */
    aw::tpl::threading::tasks::Task<void> stop() override;

    /* Outbound half of the bus contract; reached only through the subscriptions start() registers. The command is
       validated before anything else — its validity does not depend on the channel's state — and Telegram's text
       limit is applied here, the one place that knows it: a longer text goes out as consecutive messages, the first
       of them the reply. Each part is a normal sendMessage and draws on the chat's quota like any message, so the
       limiter drops a part beyond the burst with its usual Warn instead of queuing it. */
    /* ponytail: no send is queued, so a third part in the burst window is lost — queue it if a feature needs more. */
    void send(core::channel::OutgoingMessage message, core::TraceId trace_id);

    void send_typing(core::ChatId chat_id, core::TraceId trace_id);

    /* One file of this process's own disk, into the chat as a photo (tg_channel_photo.cpp). The path is the command's,
       taken whole: the producer that wrote the file named it and nothing here adds to it. The file is checked before
       anything is asked of TDLib — a refusal is one Error line and nothing is sent — and the send is TDLib's one
       request that uploads the file and sends it, so it draws on the chat's quota and the shared ceiling like a text
       message. Nothing is retried: a second request would be a second photo. */
    void send_photo(core::ChatId chat_id, std::string path, std::optional<std::string> caption, core::TraceId trace_id);

    /* One voice note, made in memory, into the chat (tg_channel_voice.cpp): the note is checked against
    `media.max_file_bytes`, written to the session's private outbox for TDLib's `inputFileLocal`, and sent by the one
    request a photo uses. `text` is what the note says — never a caption, only what the delivery is recorded with.
    The file is removed however the send ends: a refusal, TDLib's answer, the outcome, or the channel going down. */
    void send_voice(core::ChatId chat_id, std::string text, std::string audio, core::TraceId trace_id);

    /* One reaction on one message of the chat the command names. A refusal is Telegram's own answer (a message it does
       not let anyone react to, a reaction the chat stopped offering), so it is logged under the command's trace like
       any rejected send and never retried: the reaction is an aside to the reply, not a delivery owed to anyone. */
    void send_reaction(core::ChatId chat_id, core::MessageId message_id, std::string emoji, core::TraceId trace_id);

    /* The read side over this session, for the factory that hands both halves out. Null only before the constructor
       finished, which no caller sees. */
    [[nodiscard]] std::shared_ptr<ChannelQueries> queries() const noexcept { return queries_; }

    /* The owner-command half, or null when the channel was built without an audit store (RULE-ACCESS-08). */
    [[nodiscard]] std::shared_ptr<ChannelManagement> management() const noexcept { return management_; }

private:
    using SteadyClock = std::chrono::steady_clock;

    /* ----- tg_channel.cpp: the lifecycle, the receive loop, the marks and the factories ----- */

    /* The channel is a full bus participant: it consumes the commands other domains publish instead of exposing
       a send method, so outbound traffic has exactly one path and the composition root holds no channel pointer
       it could call. Registered after open() so a command can never reach a client that does not exist. */
    void subscribe_to_commands();

    /* idle → starting → running → quiescing → stopping → stopped. quiescing is stop_accepting(): inbound traffic
       has ended, commands still run; stop() accepts running or quiescing alike. */
    enum class Lifecycle : std::uint8_t { idle, starting, running, quiescing, stopping, stopped };

    static constexpr std::string_view name(Lifecycle s) noexcept {
        switch (s) {
        case Lifecycle::idle:
            return "idle";
        case Lifecycle::starting:
            return "starting";
        case Lifecycle::running:
            return "running";
        case Lifecycle::quiescing:
            return "quiescing";
        case Lifecycle::stopping:
            return "stopping";
        case Lifecycle::stopped:
            return "stopped";
        }
        return "unknown";
    }

    void set_lifecycle(Lifecycle s);

    /* Runs with lifecycle_ == starting. Anything here may throw: start()'s catch tears down what was created, the
       thread being the last thing created and the client only after the config has been read and validated. */
    void open();

    /* One iteration of the receive loop, without its exception boundary and without shutdown_step(): the
       housekeeping checks, then one receive and the dispatch of what it brought. Reports the id of the response being
       handled so that a failure can name it. Receive thread only. */
    void receive_one(std::uint64_t& req_id, std::int32_t& object_id);

    /* The catch side of the boundary: one failure is logged and forgiven, the loop goes on. Reaching
       telegram.receive_failure_limit in a row — a bus that refuses every event, memory that will not allocate — means
       nothing the loop does succeeds, so the streak ends as a terminal ChannelErrorEvent, like a session TDLib closed;
       the root then stops the channel, and a failure past the limit is logged like the first. A bus that refuses that
       event too is the one failure the boundary leaves alone: nothing else could tell the process to stop, and the
       Critical line is flushed before the publish. */
    void iteration_failed(std::uint64_t req_id, std::int32_t object_id, std::string_view what);

    /* Sends whose outcome TDLib has not reported yet: sendMessage requests still to be answered, plus the provisional
       messages waiting for updateMessageSendSucceeded / Failed. Receive thread only. */
    [[nodiscard]] std::size_t pending_sends();

    /* The tail of stop(), run by the thread that alone knows which sends are pending — stop() only sets closing_
       and joins. Two bounded steps on the injected clock, each within shutdown_step_timeout_: wait for the pending
       sends to settle, then send close and keep receiving until TDLib reports authorizationStateClosed. A step that
       runs out of time logs at Error and the shutdown goes on; the loop's exit is what stop() joins. noexcept: it
       runs outside the iteration's boundary, where a throw would leave a std::thread and end the process, so a
       failed step is logged and ends the loop. Receive thread only, once per iteration. */
    void shutdown_step() noexcept;

    /* Opens a fresh connect window of connect_timeout_sec. Receive thread only. */
    void arm_connect_deadline();

    /* The channel is permanently dead: tell the app once, through the bus, so it can exit and let the supervisor
       restart it. Once the shutdown is on purpose — stop() was called, or inbound traffic already ended — the process
       is already stopping and TDLib closing is the consequence, not an error: neither is reported. The event carries a
       fresh trace id, so a failure with no request behind it (start-up, TDLib closing) is still traceable. */
    void report_terminal(core::ErrorCode code, std::string message);

    /* Single writer of is_authorized_: the health endpoint must never disagree with the send guard. */
    void mark_authorized(bool value);

    /* After the allowlist changed: the per-sender buckets follow it, so a removed contact does not keep a quota. */
    void prune_sender_buckets();

    /* ----- tg_channel_auth.cpp: what TDLib volunteers and asks for during the login ----- */

    /* Receive thread only: routes one TDLib update (request_id 0) by its type to the auth path, the message path,
       the roster or the connection bookkeeping, and logs the ones this build ignores. */
    void handle_update_impl(td_api::object_ptr<td_api::Object> update);

    /* The config link is the single source of truth for the proxy, and it is read before the client exists: a link
       that does not parse fails the start instead of leaving a client behind. std::nullopt for an empty setting,
       which proxy_label_ then leaves empty too — the only proxy fact the log may name. */
    [[nodiscard]] std::optional<core::ProxyConfig> parse_proxy();

    /* Hands the validated link to TDLib, or disables the proxy TDLib remembered when there is none: a removed proxy
       must not outlive the setting. TDLib answers either request before authorization. */
    void apply_proxy(std::optional<core::ProxyConfig> proxy);

    /* Whom the operator should look at when the socket never reaches ready: the network, or the proxy the traffic
       goes through. */
    [[nodiscard]] std::string unreachable_hint() const;

    void send_params();

    /* A state this build cannot satisfy is a dead end — TDLib sends nothing more until it is answered — so the
       session fails once, naming what the operator has to do. */
    void reject_auth_state(std::string_view state, std::string action);

    void handle_auth_state(td_api::object_ptr<td_api::AuthorizationState> state);

    /* TDLib answers a rejected code or password with an error and stays in the same authorization state, so no new
       prompt would ever arrive: ask again, at most auth_max_attempts times in a row. Everything else needs the
       operator, and so does a limit that was reached: the session is dead and the supervisor's restart is the next
       attempt. */
    void handle_auth_error(RequestKind kind, const td_api::error& err);

    /* What the operator does about a rejected setTdlibParameters. A session made under another key — or under
       none, which in TDLib is a key too, one published in its source — cannot be opened and is never re-keyed:
       TdDb answers it with 401 "Wrong database encryption key", the only 401 on this path. */
    [[nodiscard]] std::string parameters_remedy(const td_api::error& err) const;

    /* Called on the receive thread: it only hands the request over. The blocking provider call runs on the
       prompt thread, so TDLib keeps being received while the operator thinks and stop() stays bounded. The seam is
       the channel's half of the unit: what a value sends and what a missing one means, decided here, run there. */
    void request_prompt(AuthCredential kind);

    /* ----- tg_channel_traffic.cpp: the send path and the inbound messages; tg_channel_media.cpp: what a message
       carries beyond text; tg_channel_responses.cpp: the answers to requests ----- */

    /* A command that cannot be sent as asked is rejected whole, never sent in part: the text without its media
       would be an execution the publisher could not see. One Error line with the trace, the chat and the stable code,
       and counted like every other outbound drop. `what` is the command's own name in that line. */
    void reject_send(std::string_view what, core::ChatId chat_id, const core::TraceId& trace_id, std::string reason);

    /* A photo command whose file the validation refused: the same line and the same count as a refused text send,
       with the reason in the validation's own words and never the file's path. */
    void reject_photo(core::ChatId chat_id, const core::TraceId& trace_id, PhotoRejection reason);

    /* The same line and the same count for a voice command whose note was refused or could not be written: the
        reason in the check's own words and never a path. */
    void reject_voice(core::ChatId chat_id, const core::TraceId& trace_id, VoiceRejection reason);

    /* A command that reached a channel not yet authorised cannot be executed and is not retried: the publisher is
       told through the log, with the code that distinguishes "not logged in yet" from a refused send. Typing is
       the same failure for the same reason, which is why both paths share this line; the caller counts what the
       metric means — a dropped message, not a dropped indicator. */
    static void reject_unauthorized(std::string_view what, const core::TraceId& trace_id, core::ChatId chat_id);

    /* Outbound path for user-driven traffic (send, typing, read receipts). sendMessage draws on its chat's quota
       as well as the global ceiling, and so does a photo's: it is a message in the chat. Drops are fire-and-forget by
       design, never silent: the trace and the stable code are logged. `media` is what a media send validated, which
       the request table carries to the delivery that publishes and counts it. False when the limiter dropped it —
       the caller's cue to drop what it wrote for the send. */
    bool send_request(RequestKind kind, const core::TraceId& trace_id, core::ChatId chat_id,
                      td_api::object_ptr<td_api::Function> request, MediaSend media = {});

    /* Every request goes through here and is registered before it is sent: the receive thread must never see a
       response to a request it cannot look up yet. The client is taken as one snapshot for the whole call — a
       bus-pool delivery runs while stop() resets it — and a request with no client left is logged and dropped
       rather than left in the table. The table's bound is the tracker's; the Warn that names a forgotten entry is
       here, where every log line of the channel lives. The trace travels with the request so a dropped command can be
       found in the log. */
    void send_tracked_request(RequestKind kind, const core::TraceId& trace_id, core::ChatId chat_id,
                              td_api::object_ptr<td_api::Function> request, std::uint64_t slot = 0,
                              const MediaSend& media = {});

    /* Registers the request under its slot — zero for a fire-and-forget one — and sends it; false when there is no
       client left to send it on. The one place a request leaves the channel, shared by every caller; what a send with
       no client means is each caller's, because a dropped command logs and counts and a dropped query is reported by
       the coroutine that asked. */
    [[nodiscard]] bool register_and_send(RequestKind kind, const core::TraceId& trace_id, core::ChatId chat_id,
                                         std::uint64_t slot, td_api::object_ptr<td_api::Function> request,
                                         const MediaSend& media = {});

    /* A coroutine's request — the read side's or the owner-command half's: the shared registration and send, under the
       awaiting slot, and false with no log of its own when the channel is closing or has no session, because the
       coroutine's one failure line is its own. */
    [[nodiscard]] bool send_slotted_request(RequestKind kind, const core::TraceId& trace_id, std::uint64_t slot,
                                            td_api::object_ptr<td_api::Function> request);

    /* The receive thread's half of a coroutine's request: its answer, handed to the coroutine waiting in the slot —
       never applied here. Both halves ask into the one table, so which asked is not the receive thread's business. */
    void settle_query(std::uint64_t slot, td_api::object_ptr<td_api::Object> result);

    /* The same, for a request TDLib refused: the coroutine reads the code as its request's failure, and the account's
       rate limit carries its own name. */
    void reject_query(std::uint64_t slot, std::int32_t tdlib_code);

    /* One TDLib 429, whatever the request was: it pauses every outbound request and is counted (RULE-RATE-06). */
    void honour_flood_wait(const std::optional<PendingRequest>& request, const td_api::error& err);

    /* Every waiting answer is failed here, before the members it would read are gone: the table, then each half's seam. */
    void close_waiting(std::string_view reason);

    /* The client under its mutex: every reader takes a snapshot that outlives the lock, and only the two places that
       own the lifetime — open() and the teardown — write it. */
    [[nodiscard]] std::shared_ptr<ITdClient> client_snapshot() const;
    void set_client(std::shared_ptr<ITdClient> client);

    [[nodiscard]] SteadyClock::time_point now() const { return now_fn_ ? now_fn_() : SteadyClock::now(); }

    /* Telegram's clock, as TDLib reports it: updateOption("unix_time") carries an optionValueInteger of the
       server time in whole seconds — TDLib's own estimate, the local clock plus the offset it measured against the
       server, re-sent whenever that offset moves by more than half a second (NTP step, resume from suspend).
       Every message's date_ is cut from the same clock, so the two compare without the host's wall clock in
       between: a host that runs minutes ahead or behind no longer drops fresh messages as backlog or answers the
       backlog as fresh. Receive thread only. */
    std::optional<std::int64_t> server_unix_time_;

    /* Backlog boundary in server seconds: the unix_time TDLib last reported when the session became ready — after
       any-length QR login, so the login's own backlog lies behind it. A message dated more than
       kBacklogToleranceSec (inbound_policy.hpp) before it is backlog: acknowledged, never answered (RULE-CHAT-08/09). */
    std::optional<std::int64_t> backlog_boundary_;

    /* A limiter drop is never silent: the request, its trace, the chat and the stable code are in one Warn line. */
    static void log_rate_limited(std::string_view what, const core::TraceId& trace_id, core::ChatId chat_id,
                                 const Refusal& refusal);

    /* The sender when it is a user, else null: the policy decides on that fact, never on an id's shape. */
    [[nodiscard]] static const td_api::messageSenderUser* user_sender_of(const td_api::message& msg);

    /* The message as the policy sees it: every fact gathered up front from the message, the roster, the dedup cache
       and the boundary. The lookups are pure, so gathering a fact an earlier check makes unnecessary costs nothing
       and keeps the decision in one place. */
    [[nodiscard]] InboundFacts facts_of(const td_api::message& msg, const td_api::messageSenderUser* sender) const;

    /* What a message carries beyond text, as this build names it (tg_channel_media.cpp): the Telegram handle, the stable
       id and the size of a voice note or of an image — a photo's largest size, a sticker, a video note's thumbnail —
       the kind alone for one no phase reads, or empty for text and for a content kind core has no kind for. One
       helper, because the filter and the published event must see the same attachment. */
    [[nodiscard]] static std::optional<core::channel::Attachment> media_of(const td_api::message& msg);

    /* One line per drop, in the filter's own words: the reason says which line, the message and the facts carry the
       fields. sender_uid is 0 when the sender is not a user, and only the user-sender lines name it. Debug for the
       access and kind checks, Trace for the rest, as DOMAIN_RULES says; the drop itself is counted by the caller. */
    void log_drop(DropReason reason, const td_api::message& msg, core::UserId sender_uid,
                  const InboundFacts& facts) const;

    /* Accept or drop: the policy decides from the facts, a drop is logged here in the filter's words and counted by
       the caller — which needs the reason, because a message carrying media is counted by kind as well. */
    [[nodiscard]] std::optional<DropReason> accept_message(const td_api::message& msg) const;

    void load_contacts();

    /* Filter stays closed on failure; retry with capped exponential backoff (2s, 4s, ... 60s) */
    void schedule_contacts_retry();

    void handle_query_response(std::uint64_t req_id, td_api::object_ptr<td_api::Object> result);

    /* A rejection names the call, the chat and the trace it belonged to, under a core code: the log alone shows what
       failed, for which conversation and why. */
    void handle_request_error(std::uint64_t req_id, const std::optional<PendingRequest>& request,
                              const td_api::error& err);

    /* Success payloads are applied by what was asked, never by what came back. Login and kickstart requests need
       nothing here: the authorization state that follows is their answer. */
    void handle_request_success(const PendingRequest& request, td_api::Object& result);

    /* TDLib answers a request with one fixed type; anything else is a protocol surprise and is dropped, never cast. */
    template <typename Result>
    [[nodiscard]] const Result* expect(const td_api::Object& result, const PendingRequest& request) const;

    /* The real outcome of a sendMessage, by the provisional id it answered with (TDLib reports 0 when the id never
       changed). Counted whatever TDLib says; the trace id is in the log when the entry still exists. A media send's
       entry is the one that knows the send was one: its delivery is published with its kind and its bytes counted,
       and a voice note's file is removed here, however the send ended. */
    void handle_send_outcome(const td_api::object_ptr<td_api::message>& message, core::MessageId old_message_id,
                             const td_api::error* error);

    /* Filtered counts every inbound drop: allowlist, dedupe, backlog, the media caps, empty text, rate limit; a message
       carrying a medium is also counted by kind, accepted or dropped (media_received_total).
       Our own sent messages echo back as updateNewMessage; they are not inbound traffic. */
    void handle_new_message(td_api::object_ptr<td_api::message> msg);

    std::shared_ptr<aw::tobus::IEventBus> bus_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    /* The session's one table of waiting answers, shared by the two halves that ask — held by them too, so a caller that
       outlives the channel keeps a live object. Declared before them, in the order a member is initialised. */
    std::shared_ptr<PendingQueries> slots_;
    /* The session's one table of file completions, shared by the same two halves: the read side's download and the
       owner's transfer wait in it alike, and the receive thread's one updateFile settles both. */
    std::shared_ptr<PendingDownloads> downloads_;
    /* The read side, created with the session: its send seam and clock are this object's. */
    std::shared_ptr<ChannelQueries> queries_;
    /* The owner-command half (RULE-ACCESS-08), created with the session when the channel has an audit store. */
    std::shared_ptr<ChannelManagement> management_;
    /* Created by start(); cancelled first thing in stop(). */
    std::optional<aw::tobus::Subscription> send_sub_;
    std::optional<aw::tobus::Subscription> photo_sub_;
    std::optional<aw::tobus::Subscription> voice_sub_;
    std::optional<aw::tobus::Subscription> typing_sub_;
    std::optional<aw::tobus::Subscription> reaction_sub_;
    core::TelegramConfig config_;
    /* Where a voice note is written for TDLib to upload: `outbox` under the session directory, made owner-only on the
       first use. A directory of the session, so it is on the session's volume and nobody else's. */
    std::filesystem::path outbox_;
    /* The media section: the caps the filter applies before a download, the endpoint that turns hearing on (empty =
       off), seeing's switch and the contact opt-in. Declared before the filter's rules, cut from it and from
       `telegram.answer_groups` once at construction, in the order a member is initialised. */
    core::MediaConfig media_;
    FilterRules filter_rules_;
    qr_renderer_fn qr_renderer_;
    td_client_fn td_client_factory_;

    /* Created by start(); outlives both threads because they are joined before destruction. Guarded because the
       subscriptions are cancelled first but a delivery already spawned still runs: it takes a snapshot, which keeps
       the client alive for as long as that delivery sends, while stop() clears its own reference after the joins. */
    mutable std::mutex client_mutex_;
    std::shared_ptr<ITdClient> client_;
    std::thread receive_thread_;
    /* Lifecycle protocol of start()/stop(); see Lifecycle. lifecycle_mutex_ is never held across a co_await. */
    std::mutex lifecycle_mutex_;
    std::condition_variable lifecycle_cv_;
    Lifecycle lifecycle_ = Lifecycle::idle;
    /* Credential prompts: one lazy thread, woken by request_prompt() and joined by stop(). Declared after the client
       and the receive thread, so it is destroyed before them: its last act is stop(), and a seam still running must
       find the client it sends to alive. */
    PromptThread prompt_thread_;
    std::atomic<bool> is_running_{false};
    /* The shutdown, in order: accepting_ false ends inbound traffic and silences report_terminal() (stop_accepting()
       or stop()); closing_ true makes the receive loop run shutdown_step() until it exits (stop()).
       shutdown_requested_ is set by the first shutdown step that precedes the waits — before accepting_, so a TDLib
       close that arrives while stop() is still waiting for a start() in flight is already known to be voluntary. */
    std::atomic<bool> accepting_{true};
    std::atomic<bool> closing_{false};
    std::atomic<bool> shutdown_requested_{false};
    std::atomic<bool> terminal_reported_{false};
    std::atomic<bool> is_authorized_{false};
    /* Budget of each bounded shutdown step; zero skips the waiting. */
    const std::chrono::milliseconds shutdown_step_timeout_;
    /* shutdown_step()'s progress, receive thread only. */
    bool closing_seen_ = false;
    bool close_sent_ = false;
    SteadyClock::time_point sends_deadline_at_;
    SteadyClock::time_point close_deadline_at_;
    /* Requests in flight by query id: registered from the receive thread (kickstart, getMe, getContacts), the prompt
       thread (code, password) and the bus pool (send, typing, viewMessages); taken on the receive thread.
       auth_failures_ counts rejections since the last authorization state. */
    RequestTracker request_tracker_;
    int auth_failures_ = 0;
    std::atomic<bool> contacts_loaded_{false};
    int contacts_attempts_ = 0;
    std::chrono::steady_clock::time_point contacts_retry_at_;
    /* Sent messages waiting for their outcome update, keyed by the provisional message sendMessage answered with —
       a text's, a photo's or a voice note's. Receive thread only. */
    InflightSends inflight_sends_;
    /* Deadline for reaching connectionStateReady, armed in open() and re-armed on every non-ready state; empty
       once ready, after it fired, or when disarmed. Receive thread only. */
    std::chrono::steady_clock::time_point connect_deadline_at_;
    /* Windows of connect_timeout_sec spent without reaching an established state; reset on ready. */
    int connect_windows_spent_ = 0;
    /* Receive iterations in a row that threw; a response handled cleanly resets it. Receive thread only. */
    int receive_failures_ = 0;
    /* "server:port (kind)" of the configured proxy, empty when none: what the log may name. Written in open() before
       the receive thread exists; read on the receive thread only. */
    std::string proxy_label_;
    /* The session database key as bytes TDLib takes; empty when none is configured. The hex in config_ is wiped as
       soon as this is decoded, and this container wipes itself when the channel dies. Same lifetime as
       proxy_label_: written in open() before the receive thread exists, read by send_params() on that thread. */
    platform::SecretString db_key_;

    steady_clock_fn now_fn_; /* declared before the limiters it seeds */
    trace_id_fn trace_id_fn_;
    OutboundLimiter outbound_limiter_;
    SenderLimiter sender_limiter_;
    /* Receive thread only: what TDLib said about who is who, and the dedup cache. Neither logs. */
    Roster roster_;
    SeenMessages seen_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_TG_CHANNEL_IMPL_HPP
