/** @file tg_channel_responses.cpp What the receive thread does with an answer: a query's answer goes back to the
    coroutine that asked, and everything else is applied to the channel's own state — the success table, TDLib's
    refusal, and the one place a result of an unexpected type is refused rather than cast */

#include "channel/tg_channel_impl.hpp"

#include "core/error.hpp"
#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <cstdint>
#include <optional>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

void TgChannel::handle_query_response(std::uint64_t req_id, td_api::object_ptr<td_api::Object> result) {
    if (!result) return;
    /* Whatever the answer says, the request is over; taken first so no entry outlives its response. */
    const auto request = request_tracker_.take(req_id);
    if (result->get_id() == td_api::error::ID) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
        const auto& err = static_cast<const td_api::error&>(*result);
        /* A 429 pauses every outbound request, whatever was asked (RULE-RATE-06): a coroutine's question is no
           exception, and the pause is honoured before its refusal is handed over. */
        if (err.code_ == 429) honour_flood_wait(request, err);
        /* A coroutine's refusal is its own to log, once, under the code its seam defines. */
        if (request && request->slot != 0) {
            reject_query(request->slot, err.code_);
            return;
        }
        handle_request_error(req_id, request, err);
        return;
    }
    if (!request) {
        tel::Debug("channel_tg: ignoring success for an untracked request req={} result_id={}", req_id,
                   result->get_id());
        return;
    }
    /* A slot means a coroutine asked: its answer is handed over, and never applied to the channel's state here. */
    if (request->slot != 0) {
        settle_query(request->slot, std::move(result));
        return;
    }
    handle_request_success(*request, *result);
}

void TgChannel::honour_flood_wait(const std::optional<PendingRequest>& request, const td_api::error& err) {
    /* One line and one count per 429 the account was told about, whatever request it answered: the wait pauses every
       outbound request, and `flood_wait_total` is the record of how often Telegram said it (docs/RUNTIME.md). */
    const auto cooldown = outbound_limiter_.pause_for(err.message_);
    telemetry_->flood_wait();
    tel::Warn("channel_tg: flood-wait on {} msg='{}' — pausing outbound for {}s{}",
              request ? request_name(request->kind) : "untracked", err.message_, cooldown.applied.count(),
              cooldown.capped ? " (Telegram asked for more; capped at 1h)" : "");
}

void TgChannel::handle_request_error(std::uint64_t req_id, const std::optional<PendingRequest>& request,
                                     const td_api::error& err) {
    if (!request) {
        tel::Error("channel_tg: TDLib error for an untracked request req={} code={} msg={}", req_id, err.code_,
                   err.message_);
        return;
    }
    /* A request TDLib refused will get no outcome, so a voice note's file is TDLib's no longer. */
    remove_voice_note(request->media.note_path);
    if (is_login_request(request->kind)) {
        handle_auth_error(request->kind, err);
        return;
    }
    if (request->kind == RequestKind::proxy_add) {
        /* Rejected over what the link means (the secret's bytes, the server name): core checked its shape.
           Terminal — the direct route is what the proxy was configured to avoid, and it would sit in
           `connecting` for the whole connect budget. */
        const core::Error failure(
            core::ErrorCode::config_invalid,
            fmt::format("telegram.proxy rejected by TDLib: code {} {} — check the link; TDLib would otherwise "
                        "connect directly and stay unreachable",
                        err.code_, err.message_));
        tel::Error("channel_tg: addProxy rejected error_code={} ({}) tdlib code {} {}", static_cast<int>(failure.code),
                   failure.code_name(), err.code_, err.message_);
        mark_authorized(false);
        report_terminal(failure.code, failure.message);
        return;
    }
    const core::Error failure(err.code_ == 429 ? core::ErrorCode::channel_rate_limit
                                               : request_error_code(request->kind),
                              err.message_, request->trace_id);
    tel::Error("channel_tg: {} rejected trace_id={} chat_id={} error_code={} ({}) tdlib code {} {}",
               request_name(request->kind), failure.trace_id, request->chat_id, static_cast<int>(failure.code),
               failure.code_name(), err.code_, err.message_);
    /* A send TDLib refused gets no outcome, so this line is its only count: one error, as a failed outcome is one.
       A 429 counts here too — Telegram saw the request — and stays `flood_wait_total`'s as well. */
    if (is_message_request(request->kind)) telemetry_->message_sent(core::SendStatus::error);
    if (request->kind == RequestKind::contacts) schedule_contacts_retry();
}

void TgChannel::handle_request_success(const PendingRequest& request, td_api::Object& result) {
    switch (request.kind) {
    case RequestKind::me:
        if (const auto* user = expect<td_api::user>(result, request)) {
            roster_.set_self(user->id_);
            tel::Info("channel_tg: own user_id={}", roster_.self());
        }
        break;
    case RequestKind::contacts:
        if (const auto* contacts = expect<td_api::users>(result, request)) {
            /* Rebuilt from scratch: an id admitted by an earlier authorisation has no claim on this one, so
               nothing from the previous set survives the load. The husband goes back first. */
            roster_.rebuild_contacts(contacts->user_ids_);
            prune_sender_buckets();
            contacts_loaded_ = true;
            contacts_attempts_ = 0;
            tel::Info("channel_tg: loaded {} contacts, allowlist_size={} husband_user_id={}",
                      contacts->user_ids_.size(), roster_.allowlist_size(), config_.husband_user_id);
        }
        break;
    case RequestKind::send_message:
    case RequestKind::send_photo:
    case RequestKind::send_voice:
        /* The answer is the provisional message; the real outcome arrives later as an update keyed by its id. What
           was asked travels with it — the trace and the medium: a photo's bytes, a voice note's words, bytes and
           file. An answer that is not a message ends the send here, so a note's file goes now. */
        if (const auto* provisional = expect<td_api::message>(result, request)) {
            inflight_sends_.remember(provisional->chat_id_, provisional->id_, request.trace_id, request.media);
        } else {
            remove_voice_note(request.media.note_path);
        }
        break;
    case RequestKind::authorization_state:
    case RequestKind::parameters:
    case RequestKind::qr_code:
    case RequestKind::phone_number:
    case RequestKind::code:
    case RequestKind::password:
    case RequestKind::typing:
    case RequestKind::view_messages:
    case RequestKind::reaction:
    case RequestKind::close:
    /* A query's answer never comes through here: a slot means a coroutine asked, and handle_query_response hands it
       over before this point. The cases stay so the switch remains exhaustive over every kind. */
    case RequestKind::list_chats:
    case RequestKind::chat_info:
    case RequestKind::chat_history:
    case RequestKind::search_messages:
    case RequestKind::search_chats:
    case RequestKind::file_info:
    case RequestKind::download:
    /* The owner-command half's, likewise: each is answered into the session's slot table, never applied here. */
    case RequestKind::get_user:
    case RequestKind::get_contacts:
    case RequestKind::add_contact:
    case RequestKind::delete_contacts:
    case RequestKind::import_contacts:
    case RequestKind::block_sender:
    case RequestKind::unblock_sender:
    case RequestKind::set_username:
    case RequestKind::set_bio:
    case RequestKind::set_profile_photo:
    case RequestKind::pin_message:
    case RequestKind::delete_messages:
    case RequestKind::edit_message_text:
    case RequestKind::forward_messages:
    case RequestKind::management_send:
    /* The transfers', likewise: each is answered into the session's slot table. A download's completion is not here at
       all — it arrives as updateFile, settled by the table both halves wait in. */
    case RequestKind::upload_media:
    case RequestKind::download_file_info:
    case RequestKind::management_download:
    /* The groups' and the moderation's, and the public search that precedes a join: answered into the slot table, never
       applied here. */
    case RequestKind::join_chat:
    case RequestKind::leave_chat:
    case RequestKind::create_basic_group:
    case RequestKind::create_supergroup:
    case RequestKind::search_public_chats:
    case RequestKind::get_chat_member:
    case RequestKind::set_chat_member_status:
        break;
    case RequestKind::proxy_add:
        if (const auto* added = expect<td_api::addedProxy>(result, request)) {
            tel::Info("channel_tg: proxy enabled by TDLib id={} {}", added->id_, proxy_label_);
        }
        break;
    case RequestKind::proxy_disable:
        if (expect<td_api::ok>(result, request) != nullptr) {
            tel::Debug("channel_tg: direct connection — no proxy is configured");
        }
        break;
    }
}

template <typename Result>
const Result* TgChannel::expect(const td_api::Object& result, const PendingRequest& request) const {
    if (result.get_id() == Result::ID) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
        return &static_cast<const Result&>(result);
    }
    tel::Error("channel_tg: {} answered with result_id={} instead of {} — ignored trace_id={} chat_id={}",
               request_name(request.kind), result.get_id(), Result::ID, request.trace_id, request.chat_id);
    return nullptr;
}

} // namespace aw::smlq_sfw::channel_tg
