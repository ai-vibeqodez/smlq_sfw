/** @file tg_channel.cpp TgChannel's lifecycle: the constructor and destructor, start/stop_accepting/stop, the
    command subscriptions and the lifecycle state they move. The receive loop is tg_channel_loop.cpp, the client and
    the terminal marks are tg_channel_client.cpp, and the production factories are tg_channel_factory.cpp. */

#include "channel/tg_channel_impl.hpp"

#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "platform/secret_string.hpp"
#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace platform = aw::smlq_sfw::platform;

} // namespace

TgChannel::TgChannel(std::shared_ptr<aw::tobus::IEventBus> bus, core::TelegramConfig config,
                     std::shared_ptr<core::ITelemetry> telemetry, qr_renderer_fn qr_renderer, auth_input_fn auth_input,
                     td_client_fn td_client_factory, steady_clock_fn clock, trace_id_fn trace_id,
                     std::chrono::milliseconds shutdown_step_timeout, core::MediaConfig media,
                     std::shared_ptr<core::IAuditStore> audit_store)
    : bus_(std::move(bus)),
      telemetry_(std::move(telemetry)),
      config_(std::move(config)),
      outbox_(std::filesystem::path{config_.tdlib_db_path} / "outbox"),
      media_(std::move(media)),
      filter_rules_{.answer_groups = config_.answer_groups,
                    .transcriber = !media_.transcription.endpoint.empty(),
                    .max_file_bytes = media_.max_file_bytes,
                    .voice_max_seconds = media_.voice_max_seconds,
                    .vision = media_.vision_enabled,
                    .analyse_contacts = media_.analyse_contacts,
                    .max_image_bytes = media_.max_image_bytes},
      qr_renderer_(std::move(qr_renderer)),
      td_client_factory_(std::move(td_client_factory)),
      prompt_thread_(std::move(auth_input)),
      shutdown_step_timeout_(shutdown_step_timeout),
      now_fn_(std::move(clock)),
      trace_id_fn_(std::move(trace_id)),
      outbound_limiter_(config_, now_fn_),
      sender_limiter_(config_, now_fn_),
      roster_(config_) {
    /* The two halves that ask questions are created with the session, not lazily: each wraps this object's own send and
       clock, and the factory hands them out beside the channel. They share one table of waiting answers, so the receive
       thread settles a slot without caring which half asked. The seams are lambdas rather than the members themselves so
       the pieces stay independent — the channel knows the halves exist, and neither names the channel. */
    slots_ = std::make_shared<PendingQueries>();
    downloads_ = std::make_shared<PendingDownloads>();
    queries_ = std::make_shared<ChannelQueries>(
        [this](RequestKind kind, const core::TraceId& trace, core::ChatId /*chat_id*/, std::uint64_t slot,
               td_api::object_ptr<td_api::Function> request) {
            return send_slotted_request(kind, trace, slot, std::move(request));
        },
        [this] { return now(); },
        /* The read side downloads under the larger of the two caps, so a file the filter admitted — a voice note under
           its own cap, an image under its — is never re-refused here by the other number. */
        std::max(media_.max_file_bytes, media_.max_image_bytes), slots_, downloads_);
    /* The owner-command half exists only where an audit store does (RULE-ACCESS-08): without one no operation could be
       claimed, so nothing would run and no confirmation could expire. Its clock is the wall clock, because a
       confirmation's expiry is a moment a person reads, and its nonces come from core's random source — never from the
       trace ids a message carries. */
    /* ponytail: the system wall clock — a seam only if a test must move a confirmation past its expiry here. */
    if (audit_store) {
        auto gate = std::make_shared<ConfirmationGate>(
            std::move(audit_store), config_.husband_user_id, telemetry_,
            []() -> core::Timestamp {
                return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
            },
            core::make_random_trace_id_fn(),
            [this](core::ManagementOp op, core::ChatId chat_id) {
                return outbound_limiter_.allow_management(op, chat_id);
            });
        management_ = std::make_shared<ChannelManagement>(
            std::move(gate),
            [this](RequestKind kind, const core::TraceId& trace, std::uint64_t slot,
                   td_api::object_ptr<td_api::Function> request) {
                return send_slotted_request(kind, trace, slot, std::move(request));
            },
            [this] { return now(); }, slots_, downloads_, telemetry_,
            /* The profile photo and a transfer's image kind are checked against the cap the filter admits an image
               under, so the two agree on what a photo is; a generic transfer is held to `media.max_file_bytes`. */
            media_.max_image_bytes, media_.max_file_bytes,
            /* A moderation never names the husband, and asks the chat for the account's own status by the id getMe
               reported: the roster is shared state, read here only when the operation runs. */
            config_.husband_user_id, [this] { return roster_.self(); });
    }
}

TgChannel::~TgChannel() {
    /* Nothing may still be waiting on a session that is about to end: a query coroutine is answered here, before the
       members it would read are gone, and no further request can be sent through the cleared seam. */
    close_waiting("the channel was destroyed");
    /* Subscriptions go first: a handler must never run against a member being destroyed, and the bus may deliver
       until the handle is gone. The loop then closes TDLib within its budgets as it would for stop(), without the
       lifecycle bookkeeping. */
    send_sub_.reset();
    photo_sub_.reset();
    voice_sub_.reset();
    typing_sub_.reset();
    reaction_sub_.reset();
    accepting_ = false;
    closing_ = true;
    prompt_thread_.stop();
    if (receive_thread_.joinable()) {
        tel::Debug("channel_tg: destructor joining receive_thread");
        receive_thread_.join();
    }
    if (client_snapshot()) {
        tel::Warn("channel_tg: stop() was never called — TDLib client destroyed by the destructor");
    }
    set_client(nullptr);
    /* The config's own copies die here, after the threads and the client that read them: a plain std::string
       holding a secret is wiped by its owner, and this copy lived as long as the channel. */
    platform::wipe_string(config_.api_hash);
    platform::wipe_string(config_.phone);
    platform::wipe_string(config_.proxy);
    platform::wipe_string(config_.tdlib_db_key);
}

aw::tpl::threading::tasks::Task<void> TgChannel::start() {
    {
        std::scoped_lock lock(lifecycle_mutex_);
        if (lifecycle_ != Lifecycle::idle) {
            tel::Warn("channel_tg: start() ignored — channel is {}; a channel starts once", name(lifecycle_));
            co_return;
        }
        lifecycle_ = Lifecycle::starting;
    }
    try {
        open();
        subscribe_to_commands();
        /* Inside the try because it is the last step a stop() may be waiting on: reaching it means the channel is
           fully up. */
        set_lifecycle(Lifecycle::running);
    } catch (...) {
        /* Whatever open() got as far as starting is torn down in the destructor's order — the subscriptions, the
           prompt thread, then the loop that closes TDLib within its budgets — so that idle really means nothing
           runs: a stop() joins at once instead of waiting for a start that will not complete, and the client is not
           left to a destructor that would close it unbounded. A failure here cannot be repaired either way: the
           throw goes on to the caller. */
        send_sub_.reset();
        photo_sub_.reset();
        voice_sub_.reset();
        typing_sub_.reset();
        prompt_thread_.stop();
        closing_ = true;
        if (receive_thread_.joinable()) receive_thread_.join();
        /* The loop that could still have answered a coroutine is joined: nothing is left to wait for, and a request sent
           from here on finds no session. */
        close_waiting("the channel failed to start");
        set_client(nullptr);
        set_lifecycle(Lifecycle::idle);
        throw;
    }
    co_return;
}

void TgChannel::stop_accepting() {
    {
        std::scoped_lock lock(lifecycle_mutex_);
        if (lifecycle_ != Lifecycle::running) {
            tel::Warn("channel_tg: stop_accepting() ignored — channel is {}", name(lifecycle_));
            return;
        }
        lifecycle_ = Lifecycle::quiescing;
    }
    tel::Info("channel_tg: quiescing — no new message is accepted; commands still are");
    accepting_ = false;
}

aw::tpl::threading::tasks::Task<void> TgChannel::stop() {
    /* The earliest point the shutdown is on purpose: a TDLib close from here on is the consequence of this call, not
       a failure, and so is one that arrives while this call is still waiting for a start() in flight below — which is
       where the close would otherwise be reported and turn a SIGTERM into a non-zero exit. */
    shutdown_requested_ = true;
    {
        std::unique_lock lock(lifecycle_mutex_);
        /* A start() in flight owns the thread handle until it returns; a stop() in flight does the teardown. */
        lifecycle_cv_.wait(lock,
                           [this]() { return lifecycle_ != Lifecycle::starting && lifecycle_ != Lifecycle::stopping; });
        if (lifecycle_ == Lifecycle::stopped) {
            tel::Warn("channel_tg: stop() ignored — channel is already stopped");
            co_return;
        }
        lifecycle_ = Lifecycle::stopping;
    }

    tel::Info("channel_tg: stopping");
    accepting_ = false;

    /* First, so no new delivery enters send() while the client is being torn down. */
    send_sub_.reset();
    photo_sub_.reset();
    voice_sub_.reset();
    typing_sub_.reset();
    reaction_sub_.reset();

    /* Before closing_, so a prompt still waiting for the operator cannot send a code after the close. */
    prompt_thread_.stop();

    closing_ = true;
    if (receive_thread_.joinable()) {
        tel::Debug("channel_tg: joining receive_thread");
        receive_thread_.join();
    }
    /* The loop that answers a coroutine is joined above: every request still waiting is answered now rather than left
       suspended for an answer that cannot come, and one started after this line finds no session. */
    close_waiting("the channel stopped");
    const bool had_client = client_snapshot() != nullptr;
    set_client(nullptr);
    if (had_client) tel::Info("channel_tg: TDLib client destroyed");
    /* Nothing more can arrive or be sent: an orderly fact for consumers, distinct from ChannelErrorEvent. Everything
       this call had to do is done before it is published, and the lifecycle is told last, so a second concurrent
       stop() waiting on the condition variable returns only once the channel is really torn down. */
    bus_->publish(core::channel::ChannelStoppedEvent{});
    tel::Info("channel_tg: stopped");
    set_lifecycle(Lifecycle::stopped);
    co_return;
}

void TgChannel::subscribe_to_commands() {
    send_sub_ = bus_->subscribe<core::channel::SendMessageCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [this](core::channel::SendMessageCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
            tel::Debug("channel_tg: SendMessageCommand trace={} chat={}", cmd.trace_id, cmd.message.chat_id);
            send(std::move(cmd.message), std::move(cmd.trace_id));
            co_return;
        });
    photo_sub_ = bus_->subscribe<core::channel::SendPhotoCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [this](core::channel::SendPhotoCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
            /* The path and the caption stay out of the line: the send itself logs the trace, the chat and the
               file's size, and nothing more of the file. */
            tel::Debug("channel_tg: SendPhotoCommand trace={} chat={}", cmd.trace_id, cmd.chat_id);
            send_photo(cmd.chat_id, std::move(cmd.path), std::move(cmd.caption), std::move(cmd.trace_id));
            co_return;
        });
    voice_sub_ = bus_->subscribe<core::channel::SendVoiceCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [this](core::channel::SendVoiceCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
            /* The words and the bytes stay out of the line: the send itself logs the trace, the chat and the note's
               size, and nothing more of the note. */
            tel::Debug("channel_tg: SendVoiceCommand trace={} chat={}", cmd.trace_id, cmd.chat_id);
            send_voice(cmd.chat_id, std::move(cmd.text), std::move(cmd.audio), std::move(cmd.trace_id));
            co_return;
        });
    typing_sub_ = bus_->subscribe<core::channel::SendTypingCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [this](core::channel::SendTypingCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
            tel::Trace("channel_tg: SendTypingCommand trace={} chat={}", cmd.trace_id, cmd.chat_id);
            send_typing(cmd.chat_id, std::move(cmd.trace_id));
            co_return;
        });
    reaction_sub_ = bus_->subscribe<core::channel::SetReactionCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [this](core::channel::SetReactionCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
            tel::Debug("channel_tg: SetReactionCommand trace={} chat={} msg={}", cmd.trace_id, cmd.chat_id,
                       cmd.message_id);
            send_reaction(cmd.chat_id, cmd.message_id, std::move(cmd.emoji), std::move(cmd.trace_id));
            co_return;
        });
}

void TgChannel::close_waiting(std::string_view reason) {
    /* The shared table first — both halves wait in it — then each half's own send seam, so neither reaches a channel
       that is being torn down. */
    if (slots_) slots_->fail_all(core::ErrorCode::channel_query_fail, reason);
    if (queries_) queries_->close(reason);
    if (management_) management_->close();
}

void TgChannel::set_lifecycle(Lifecycle s) {
    {
        std::scoped_lock lock(lifecycle_mutex_);
        lifecycle_ = s;
    }
    lifecycle_cv_.notify_all();
}

} // namespace aw::smlq_sfw::channel_tg
