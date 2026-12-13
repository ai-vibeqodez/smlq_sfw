/** @file tg_channel_loop.cpp The receive loop: open() (the session directory, the key, the proxy, the client and the
    thread), one iteration with its exception boundary, the connect windows and the bounded shutdown step. */

#include "channel/tg_channel_impl.hpp"

#include "core/error.hpp"
#include "platform/private_dir.hpp"
#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <td/telegram/td_api.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace platform = aw::smlq_sfw::platform;

} // namespace

void TgChannel::open() {
    is_running_ = true;
    /* Armed before the first update: a TDLib that never reports a connection state is as unreachable as one
       that reports `connecting` forever. */
    connect_deadline_at_ = now() + std::chrono::seconds(config_.connect_timeout_sec);
    connect_windows_spent_ = 0;
    telemetry_->set_connection_state(core::ConnectionState::connecting);

    tel::Info("channel_tg: starting, db={}", config_.tdlib_db_path);

    /* The directory holds the account's authorisation key, so it is the owner's alone — create_directories by
     * itself would leave it at the umask's 0755 (POSIX) or under whatever the parent grants (Windows). Failure is
     * reported through the error code (a path below a regular file, a read-only parent): check it, or the start
     * would continue and fail later inside TDLib with a message that names neither the path nor the cause.
     * Anything here may throw; app maps it to exit 3. */
    auto dir = platform::ensure_private_directory(config_.tdlib_db_path);
    if (!dir) {
        constexpr core::ErrorCode kCode = core::ErrorCode::storage_unavailable;
        tel::Critical("channel_tg: cannot prepare tdlib db directory '{}' [{}]: {}", config_.tdlib_db_path,
                      core::Error{kCode, ""}.code_name(), dir.error().message());
        throw std::runtime_error(fmt::format("tdlib db directory '{}' cannot be prepared: {}", config_.tdlib_db_path,
                                             dir.error().message()));
    }
    if (dir->tightened) {
        tel::Warn("channel_tg: tdlib db directory '{}' was accessible to others — restricted to its owner",
                  config_.tdlib_db_path);
    }
    tel::Debug("channel_tg: tdlib db directory ready created={} path={}", dir->created, config_.tdlib_db_path);

    /* The key TDLib encrypts the session with, decoded once here and sent with the parameters. Unreachable
     * after core's validation; fail closed like any other start failure. The key itself is never logged, only
     * its length. */
    if (config_.tdlib_db_key.empty()) {
        tel::Warn("channel_tg: telegram.tdlib_db_key is empty — the session in '{}' is protected by the file "
                  "mode alone, since TDLib then encrypts with a key published in its source; set a key from "
                  "`openssl rand -hex 32` before the first login",
                  config_.tdlib_db_path);
    } else if (auto key = core::parse_tdlib_db_key(config_.tdlib_db_key); !key) {
        tel::Critical("channel_tg: telegram.tdlib_db_key is invalid: {}", key.error());
        throw std::runtime_error(key.error());
    } else {
        /* The decoded bytes are the only copy the channel keeps; the hex in config_ is never needed again. */
        db_key_ = platform::SecretString{std::move(*key)};
        platform::wipe_string(config_.tdlib_db_key);
        tel::Info("channel_tg: tdlib session database encrypted ({}-byte key)", db_key_.view().size());
    }

    /* The proxy link is parsed before the client exists: a start that cannot go through it must not own one. */
    auto proxy = parse_proxy();

    if (!client_snapshot()) set_client(td_client_factory_());
    apply_proxy(std::move(proxy));

    /* Kickstart TDLib auth flow — without an initial request, no updates arrive */
    send_tracked_request(RequestKind::authorization_state, {}, 0, td_api::make_object<td_api::getAuthorizationState>());
    tel::Debug("channel_tg: sent getAuthorizationState to kickstart TDLib");

    /* Start receive loop in a dedicated thread — TDLib requires single-threaded receive() */
    receive_thread_ = std::thread([this]() {
        tel::Debug("channel_tg: receive_loop started thread_id={}",
                   std::hash<std::thread::id>{}(std::this_thread::get_id()));
        while (is_running_) {
            /* What the failure log names when the iteration throws: the response being handled, 0 and 0
               between two responses. */
            std::uint64_t req_id = 0;
            std::int32_t object_id = 0;
            /* The thread's exception boundary. Nothing a handler or the bus throws may leave this thread: that
               would end the process without a log line, without closing TDLib, and before the next update. */
            try {
                receive_one(req_id, object_id);
            } catch (const std::exception& e) {
                iteration_failed(req_id, object_id, e.what());
            } catch (...) {
                iteration_failed(req_id, object_id, "unknown exception");
            }
            /* Last thing in the iteration and outside the boundary of what it received, but not without one of its
               own: everything received has been applied to the pending sends and the auth state before the shutdown
               decides on them, and whatever the iteration did — threw included — the shutdown must progress, or
               stop() would join a loop that never exits. */
            shutdown_step();
        }
        tel::Debug("channel_tg: receive_loop exited");
        /* A dead receive loop can no longer serve the session, whatever TDLib last reported. */
        mark_authorized(false);
    });
}

void TgChannel::receive_one(std::uint64_t& req_id, std::int32_t& object_id) {
    /* A request whose answer never came is answered with its deadline error, on the same injected clock as every other
       deadline here: a TDLib that stops answering must not keep a coroutine suspended forever. The slots are the
       session's — both halves wait in them — and the downloads are the read side's own. */
    if (slots_) slots_->expire(now());
    if (queries_) queries_->expire(now());
    if (contacts_retry_at_ != SteadyClock::time_point{} && now() >= contacts_retry_at_) {
        contacts_retry_at_ = {};
        load_contacts();
    }
    /* Checked on the receive thread, against the injected clock: a blocked network is terminal, with
       the operator action in the message, instead of a bot that looks alive and never answers. Not once
       inbound traffic has ended: the socket is about to be closed on purpose. */
    if (accepting_ && connect_deadline_at_ != SteadyClock::time_point{} && now() >= connect_deadline_at_) {
        /* One window expired. TDLib reconnects on its own, so a retry is simply another window; a blip
           costs one, a blocked network spends the whole budget. The last window is terminal. */
        ++connect_windows_spent_;
        if (connect_windows_spent_ >= config_.connect_attempts) {
            connect_deadline_at_ = {};
            tel::Critical("channel_tg: Telegram unreachable — not connected {}s after the last state "
                          "change, {} windows spent (authorized from disk; the socket never reached ready)",
                          config_.connect_timeout_sec, config_.connect_attempts);
            report_terminal(core::ErrorCode::channel_connection_fail,
                            fmt::format("Telegram unreachable from this network: not connected {}s after "
                                        "the last state change, {} attempts. The session is authorized, so {}",
                                        config_.connect_timeout_sec, config_.connect_attempts, unreachable_hint()));
        } else {
            tel::Warn("channel_tg: not connected after {}s, attempt {}/{} — giving the socket another "
                      "window",
                      config_.connect_timeout_sec, connect_windows_spent_, config_.connect_attempts);
            arm_connect_deadline();
        }
    }

    /* receive() blocks up to 0.1s — keeps the loop responsive without spin. One snapshot of the client per
       iteration: the loop is the thread that owns it, but reading it under the guard is what every reader does, and a
       null snapshot means the channel has no client to receive from. */
    const auto client = client_snapshot();
    if (!client) return;
    auto response = client->receive(0.1);
    if (!response.object) return;
    req_id = response.request_id;
    object_id = response.object->get_id();
    if (req_id == 0) {
        handle_update_impl(std::move(response.object));
    } else {
        handle_query_response(req_id, std::move(response.object));
    }
    /* Handled cleanly, so the next failure starts a new streak. An idle receive deliberately does not count as
       success: a bus that refuses every event must reach the limit however sparse the traffic is. */
    receive_failures_ = 0;
}

void TgChannel::iteration_failed(std::uint64_t req_id, std::int32_t object_id, std::string_view what) {
    constexpr core::ErrorCode kCode = core::ErrorCode::bus_publish_fail;
    ++receive_failures_;
    tel::Error("channel_tg: receive iteration failed error_code={} ({}) req={} object_id={} failure {}/{}: {}",
               static_cast<int>(kCode), core::Error{kCode, ""}.code_name(), req_id, object_id, receive_failures_,
               config_.receive_failure_limit, what);
    if (receive_failures_ != config_.receive_failure_limit) return;
    report_terminal(kCode, fmt::format("{} receive iterations in a row failed, the last while handling req={} "
                                       "object_id={}: {} — the channel cannot deliver Telegram traffic; the "
                                       "process exits so the supervisor's restart is the next attempt",
                                       config_.receive_failure_limit, req_id, object_id, what));
}

std::size_t TgChannel::pending_sends() {
    /* The three requests that put a message into a chat — a text's, a photo's and a voice note's (is_message_request) — plus the
       provisional messages of any of them still waiting for their outcome update. */
    return request_tracker_.count(RequestKind::send_message) + request_tracker_.count(RequestKind::send_photo) +
           request_tracker_.count(RequestKind::send_voice) + inflight_sends_.size();
}

void TgChannel::shutdown_step() noexcept {
    if (!closing_ || !is_running_) return;
    /* Its own boundary: the tracker's map and the client's send can throw, and a throw here would leave a
       std::thread, ending the process without a log line and without closing TDLib. A close that cannot be sent is
       the end of what the loop waits for, so it stops and stop() joins it. */
    try {
        const auto t = now();
        if (!close_sent_) {
            if (!closing_seen_) {
                closing_seen_ = true;
                sends_deadline_at_ = t + shutdown_step_timeout_;
                if (const auto n = pending_sends(); n > 0) {
                    tel::Info("channel_tg: {} send(s) pending — waiting up to {}ms before the close", n,
                              shutdown_step_timeout_.count());
                }
            }
            const auto n = pending_sends();
            if (n > 0 && t < sends_deadline_at_) return;
            if (n > 0) {
                tel::Error("channel_tg: {} send(s) still without an outcome after {}ms — closing TDLib anyway", n,
                           shutdown_step_timeout_.count());
            }
            tel::Info("channel_tg: closing TDLib");
            close_sent_ = true;
            close_deadline_at_ = t + shutdown_step_timeout_;
            send_tracked_request(RequestKind::close, {}, 0, td_api::make_object<td_api::close>());
            return;
        }
        if (t >= close_deadline_at_) {
            tel::Error("channel_tg: TDLib did not confirm close within {}ms — stopping the receive loop anyway",
                       shutdown_step_timeout_.count());
            is_running_ = false;
        }
    } catch (const std::exception& e) {
        tel::Error("channel_tg: shutdown step failed: {}", e.what());
        is_running_ = false;
    } catch (...) {
        tel::Error("channel_tg: shutdown step failed with an unknown exception");
        is_running_ = false;
    }
}

} // namespace aw::smlq_sfw::channel_tg
