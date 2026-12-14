/** @file tg_channel_traffic.cpp TgChannel's traffic: the send path and its refusals (validated, limited, registered,
    sent), the outcome of a sent message — a text's, a photo's or a voice note's — and the inbound message from the
    filter to the bus. What a message carries beyond text is tg_channel_media.cpp's, the photo and voice sends are
    tg_channel_photo.cpp's and tg_channel_voice.cpp's, the answers to requests are tg_channel_responses.cpp's and the
    read side's requests are tg_channel_queries.cpp's. */

#include "channel/tg_channel_impl.hpp"

#include "outbound/outbound_policy.hpp"
#include "outbound/outbound_text.hpp"

#include "core/error.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

using aw::smlq_sfw::core::ChatId;
using aw::smlq_sfw::core::MessageId;
using aw::smlq_sfw::core::TraceId;

void TgChannel::send(core::channel::OutgoingMessage message, TraceId trace_id) {
    /* A delivery already spawned when stop() cancelled the subscriptions still runs. It must not reach a client
       that is being torn down, and it has nowhere left to go: dropped through the same line as a send to a channel
       that is not authorised. */
    const auto client = client_snapshot();
    if (closing_ || !client) {
        reject_unauthorized("send", trace_id, message.chat_id);
        telemetry_->message_sent(core::SendStatus::dropped);
        return;
    }
    if (const auto rejection = validate_outbound(message, is_authorized_)) {
        switch (*rejection) {
        case SendRejection::empty_text:
            reject_send("sendMessage", message.chat_id, trace_id, "empty text");
            return;
        case SendRejection::attachments:
            reject_send("sendMessage", message.chat_id, trace_id,
                        fmt::format("{} attachment(s) — this build sends text only", message.attachments.size()));
            return;
        case SendRejection::not_authorized:
            reject_unauthorized("send", trace_id, message.chat_id);
            telemetry_->message_sent(core::SendStatus::dropped);
            return;
        }
    }

    const auto parts = split_message_text(message.text);
    if (parts.size() > 1) {
        tel::Debug("channel_tg: text over Telegram's limit — sending in {} parts chat_id={} trace_id={}", parts.size(),
                   message.chat_id, trace_id);
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& part = parts.at(i);
        tel::Debug("channel_tg: sending text chat_id={} trace_id={} len={}", message.chat_id, trace_id, part.size());

        auto content = td_api::make_object<td_api::inputMessageText>();
        content->text_ = td_api::make_object<td_api::formattedText>();
        content->text_->text_ = part;

        auto msg = td_api::make_object<td_api::sendMessage>();
        msg->chat_id_ = message.chat_id;
        msg->input_message_content_ = std::move(content);

        /* Only the first part is the reply; the rest follow as plain messages of the chat. */
        if (i == 0 && message.reply_to_message_id) {
            auto reply_obj = td_api::make_object<td_api::inputMessageReplyToMessage>();
            reply_obj->message_id_ = *message.reply_to_message_id;
            msg->reply_to_ = std::move(reply_obj);
        }

        send_request(RequestKind::send_message, trace_id, message.chat_id, std::move(msg));
    }
}

void TgChannel::send_typing(ChatId chat_id, TraceId trace_id) {
    if (!is_authorized_) {
        reject_unauthorized("send_typing", trace_id, chat_id);
        return;
    }

    tel::Trace("channel_tg: send_typing chat_id={} trace_id={}", chat_id, trace_id);

    auto action = td_api::make_object<td_api::sendChatAction>();
    action->chat_id_ = chat_id;
    action->action_ = td_api::make_object<td_api::chatActionTyping>();
    send_request(RequestKind::typing, trace_id, chat_id, std::move(action));
}

void TgChannel::send_reaction(ChatId chat_id, MessageId message_id, std::string emoji, TraceId trace_id) {
    if (!is_authorized_) {
        reject_unauthorized("send_reaction", trace_id, chat_id);
        return;
    }

    tel::Trace("channel_tg: send_reaction chat_id={} msg={} trace_id={}", chat_id, message_id, trace_id);

    std::vector<td_api::object_ptr<td_api::ReactionType>> reactions;
    reactions.emplace_back(td_api::make_object<td_api::reactionTypeEmoji>(emoji));
    /* TDLib replaces the message's whole reaction set with this one: the build puts one reaction on a message, which
       is what the tool offered. */
    send_request(RequestKind::reaction, trace_id, chat_id,
                 td_api::make_object<td_api::setMessageReactions>(chat_id, message_id, std::move(reactions), false));
}

void TgChannel::reject_send(std::string_view what, ChatId chat_id, const TraceId& trace_id, std::string reason) {
    const core::Error err(core::ErrorCode::channel_send_fail, std::move(reason), trace_id);
    tel::Error("channel_tg: {} rejected trace_id={} chat_id={} error_code={} ({}) — {}", what, err.trace_id, chat_id,
               static_cast<int>(err.code), err.code_name(), err.message);
    telemetry_->message_sent(core::SendStatus::dropped);
}

void TgChannel::reject_unauthorized(std::string_view what, const TraceId& trace_id, ChatId chat_id) {
    const core::Error err(core::ErrorCode::channel_auth_fail, "not authorized", trace_id);
    tel::Error("channel_tg: {} rejected trace_id={} chat_id={} error_code={} ({}) — {}", what, err.trace_id, chat_id,
               static_cast<int>(err.code), err.code_name(), err.message);
}

bool TgChannel::send_request(RequestKind kind, const TraceId& trace_id, ChatId chat_id,
                             td_api::object_ptr<td_api::Function> request, MediaSend media) {
    /* A photo or a voice note is a message in its chat as much as a text is: it draws on the chat's quota before the
       shared ceiling (RULE-RATE-03), and a drop of any is counted as a dropped message. */
    const auto refusal = outbound_limiter_.allow(is_message_request(kind) ? std::optional{chat_id} : std::nullopt);
    if (refusal) {
        log_rate_limited(request_name(kind), trace_id, chat_id, *refusal);
        if (is_message_request(kind)) telemetry_->message_sent(core::SendStatus::dropped);
        return false;
    }
    send_tracked_request(kind, trace_id, chat_id, std::move(request), 0, media);
    return true;
}

bool TgChannel::register_and_send(RequestKind kind, const TraceId& trace_id, ChatId chat_id, std::uint64_t slot,
                                  td_api::object_ptr<td_api::Function> request, const MediaSend& media) {
    /* One snapshot for the whole call: stop() resets the member after the joins, and a delivery that is already
       running would otherwise read it concurrently. The local keeps the client alive until the send returns. */
    const auto client = client_snapshot();
    if (!client) return false;
    const auto registration = request_tracker_.register_request(kind, trace_id, chat_id, slot, media);
    if (registration.forgotten_id != 0) {
        tel::Warn("channel_tg: {} requests in flight — req={} is forgotten and its answer will be untracked",
                  RequestTracker::kMaxPendingRequests, registration.forgotten_id);
    }
    client->send(registration.id, std::move(request));
    return true;
}

void TgChannel::send_tracked_request(RequestKind kind, const TraceId& trace_id, ChatId chat_id,
                                     td_api::object_ptr<td_api::Function> request, std::uint64_t slot,
                                     const MediaSend& media) {
    if (register_and_send(kind, trace_id, chat_id, slot, std::move(request), media)) return;
    /* No client left to send on: a note written for the send has nobody left to upload it. */
    remove_voice_note(media.note_path);
    const core::Error err(core::ErrorCode::channel_send_fail, "no TDLib client — the channel is not running", trace_id);
    tel::Error("channel_tg: {} dropped trace_id={} chat_id={} error_code={} ({}) — {}", request_name(kind),
               err.trace_id, chat_id, static_cast<int>(err.code), err.code_name(), err.message);
    if (is_message_request(kind)) telemetry_->message_sent(core::SendStatus::dropped);
}

void TgChannel::log_rate_limited(std::string_view what, const TraceId& trace_id, ChatId chat_id,
                                 const Refusal& refusal) {
    const core::Error err(core::ErrorCode::channel_rate_limit, "", trace_id);
    tel::Warn("channel_tg: {} dropped trace_id={} chat_id={} error_code={} ({}) — {} ({}ms left)", what, err.trace_id,
              chat_id, static_cast<int>(err.code), err.code_name(), refusal.gate, refusal.wait.count());
}

void TgChannel::load_contacts() {
    tel::Debug("channel_tg: requesting contacts attempt={}", contacts_attempts_);
    send_tracked_request(RequestKind::contacts, {}, 0, td_api::make_object<td_api::getContacts>());
}

void TgChannel::schedule_contacts_retry() {
    const auto delay = std::chrono::seconds(std::min<std::int64_t>(60, std::int64_t{2} << contacts_attempts_));
    if (contacts_attempts_ < 16) ++contacts_attempts_;
    contacts_retry_at_ = now() + delay;
    tel::Warn("channel_tg: getContacts will be retried in {}s, only husband is allowed meanwhile", delay.count());
}

void TgChannel::handle_send_outcome(const td_api::object_ptr<td_api::message>& message, MessageId old_message_id,
                                    const td_api::error* error) {
    const ChatId chat_id = message ? message->chat_id_ : 0;
    const MessageId message_id = message ? message->id_ : old_message_id;
    const auto provisional_id = old_message_id != 0 ? old_message_id : message_id;
    /* An outcome without its message names no chat, so the provisional id alone identifies the send — and frees its
       entry: left in the list, it would be a pending send that the next stop() waits its first budget for. */
    const auto send =
        message ? inflight_sends_.take(chat_id, provisional_id) : inflight_sends_.take_by_id(provisional_id);
    const auto trace_id = send ? send->trace_id : TraceId{};
    /* However the send ended, TDLib is done with a voice note's file; a text's and a photo's carry none. */
    if (send) remove_voice_note(send->media.note_path);
    if (error == nullptr) {
        tel::Debug("channel_tg: message send succeeded chat_id={} msg={} trace_id={}", chat_id, message_id, trace_id);
        telemetry_->message_sent(core::SendStatus::ok);
        /* The send outcome is the only place the bot's own message id and date exist: Memory stores the reply under
        this id, never a synthetic one. What was asked decides what the fact says, never what came back: a photo's
        text is its caption and its kind `image`, a voice note's text is the words the command gave it — its message
        carries none — and its kind `voice`, so the stored turn keeps its provenance and a prompt renders it behind
        `[photo] ` or `[voice note] ` as it renders one of his; a text's is what Telegram echoed, typos included. */
        if (message && message->content_) {
            core::channel::MessageSentEvent sent;
            sent.trace_id = trace_id;
            sent.chat_id = message->chat_id_;
            sent.message_id = message->id_;
            if (const auto* sender = user_sender_of(*message); sender != nullptr) {
                sent.sender_user_id = sender->user_id_;
            }
            sent.sent_at = core::Timestamp{std::chrono::seconds{static_cast<std::int64_t>(message->date_)}};
            if (send && send->media.kind == core::MessageKind::voice) {
                /* The note is in the chat now, so its bytes are in the series; its words are the command's. */
                sent.text = send->media.text;
                sent.kind = core::MessageKind::voice;
                telemetry_->generated_media_bytes(core::GeneratedMediaKind::audio, send->media.bytes);
                bus_->publish(std::move(sent));
            } else if (send && send->media.kind == core::MessageKind::image) {
                /* TDLib has no RTTI: the id is checked before the cast, and a photo that came back as something
                   else is still the delivery that was asked for, published with no caption under it. The bytes are
                   the file's, as it was validated: the picture is in the chat now, so it is in the series. */
                if (message->content_->get_id() == td_api::messagePhoto::ID) {
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was checked
                    const auto& content = static_cast<const td_api::messagePhoto&>(*message->content_);
                    if (content.caption_) sent.text = content.caption_->text_;
                }
                sent.kind = core::MessageKind::image;
                telemetry_->generated_media_bytes(core::GeneratedMediaKind::image, send->media.bytes);
                bus_->publish(std::move(sent));
            } else if (message->content_->get_id() == td_api::messageText::ID) {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
                const auto& content = static_cast<const td_api::messageText&>(*message->content_);
                if (content.text_) sent.text = content.text_->text_;
                bus_->publish(std::move(sent));
            }
        }
        return;
    }
    const core::Error failure(core::ErrorCode::channel_send_fail, error->message_, trace_id);
    tel::Error("channel_tg: message send failed chat_id={} msg={} trace_id={} error_code={} ({}) tdlib code {} {}",
               chat_id, message_id, failure.trace_id, static_cast<int>(failure.code), failure.code_name(), error->code_,
               error->message_);
    telemetry_->message_sent(core::SendStatus::error);
}

const td_api::messageSenderUser* TgChannel::user_sender_of(const td_api::message& msg) {
    if (!msg.sender_id_ || msg.sender_id_->get_id() != td_api::messageSenderUser::ID) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
    return static_cast<const td_api::messageSenderUser*>(msg.sender_id_.get());
}

InboundFacts TgChannel::facts_of(const td_api::message& msg, const td_api::messageSenderUser* sender) const {
    const auto self = roster_.self();
    return {
        .is_outgoing = msg.is_outgoing_,
        .is_self = sender != nullptr && self != 0 && sender->user_id_ == self,
        .chat_kind = roster_.chat_kind(msg.chat_id_),
        .user_sender = sender != nullptr,
        .sender_kind = sender != nullptr ? roster_.sender_kind(sender->user_id_) : std::nullopt,
        .admitted = sender != nullptr && roster_.is_admitted(sender->user_id_),
        .has_text = msg.content_ && msg.content_->get_id() == td_api::messageText::ID,
        .backlog_boundary = backlog_boundary_,
        .date = static_cast<std::int64_t>(msg.date_),
        .duplicate = seen_.contains(msg.chat_id_, msg.id_, now()),
        .husband = sender != nullptr && roster_.is_husband(sender->user_id_),
        .media = media_of(msg),
    };
}

void TgChannel::log_drop(DropReason reason, const td_api::message& msg, core::UserId sender_uid,
                         const InboundFacts& facts) const {
    /* A line names only the facts its reason checked: not_private the chat kind, not_regular the sender kind,
       backlog the boundary. decide() tested each before choosing the reason, so the access is safe; the checker
       cannot see that contract from here. */
    // NOLINTBEGIN(bugprone-unchecked-optional-access)
    switch (reason) {
    case DropReason::outgoing:
        tel::Trace("channel_tg: filter drop — is_outgoing chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    case DropReason::self_sent:
        tel::Trace("channel_tg: filter drop — self-sent chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    case DropReason::chat_unknown:
        tel::Debug("channel_tg: filter drop — chat type not known yet chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    case DropReason::not_private:
        tel::Debug("channel_tg: filter drop — not a private chat chat={} msg={} chat_type={}", msg.chat_id_, msg.id_,
                   kind_name(facts.chat_kind.value()));
        break;
    case DropReason::group_answering_off:
        tel::Debug("channel_tg: filter drop — group answering is off chat={} msg={} chat_type={} "
                   "(telegram.answer_groups)",
                   msg.chat_id_, msg.id_, kind_name(facts.chat_kind.value()));
        break;
    case DropReason::non_user_sender:
        tel::Debug("channel_tg: filter drop — non-user sender chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    case DropReason::sender_unknown:
        tel::Debug("channel_tg: filter drop — sender type not known yet chat={} msg={} sender={}", msg.chat_id_,
                   msg.id_, sender_uid);
        break;
    case DropReason::not_regular:
        tel::Debug("channel_tg: filter drop — sender is not a regular user chat={} msg={} sender={} user_type={}",
                   msg.chat_id_, msg.id_, sender_uid, kind_name(facts.sender_kind.value()));
        break;
    case DropReason::not_admitted:
        tel::Debug("channel_tg: filter drop — sender not allowed chat={} sender={} contacts_loaded={}", msg.chat_id_,
                   sender_uid, contacts_loaded_.load());
        break;
    case DropReason::non_text:
        tel::Trace("channel_tg: filter drop — non-text content chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    case DropReason::media_from_contact:
        tel::Debug("channel_tg: filter drop — a contact's voice note is not transcribed chat={} msg={} sender={}",
                   msg.chat_id_, msg.id_, sender_uid);
        break;
    case DropReason::media_disabled:
        tel::Debug("channel_tg: filter drop — no transcriber is configured chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    case DropReason::media_too_large:
        tel::Debug("channel_tg: filter drop — voice note is {} bytes, over the {}-byte cap chat={} msg={}",
                   facts.media->size_bytes, media_.max_file_bytes, msg.chat_id_, msg.id_);
        break;
    case DropReason::media_too_long:
        tel::Debug("channel_tg: filter drop — voice note is {}s, over the {}s cap chat={} msg={}",
                   facts.media->duration_seconds, media_.voice_max_seconds, msg.chat_id_, msg.id_);
        break;
    case DropReason::image_from_contact:
        tel::Debug("channel_tg: filter drop — a contact's image is not described chat={} msg={} sender={}",
                   msg.chat_id_, msg.id_, sender_uid);
        break;
    case DropReason::vision_disabled:
        tel::Debug("channel_tg: filter drop — vision is off, no image is described chat={} msg={}", msg.chat_id_,
                   msg.id_);
        break;
    case DropReason::image_too_large:
        tel::Debug("channel_tg: filter drop — image is {} bytes, over the {}-byte cap chat={} msg={}",
                   facts.media->size_bytes, media_.max_image_bytes, msg.chat_id_, msg.id_);
        break;
    case DropReason::before_ready:
        tel::Debug("channel_tg: filter drop — backlog before the session was ready chat={} msg={}", msg.chat_id_,
                   msg.id_);
        break;
    case DropReason::backlog:
        tel::Debug("channel_tg: filter drop — backlog msg age={}s chat={} msg={}",
                   facts.backlog_boundary.value() - facts.date, msg.chat_id_, msg.id_);
        break;
    case DropReason::duplicate:
        tel::Trace("channel_tg: filter drop — duplicate chat={} msg={}", msg.chat_id_, msg.id_);
        break;
    }
    // NOLINTEND(bugprone-unchecked-optional-access)
}

std::optional<DropReason> TgChannel::accept_message(const td_api::message& msg) const {
    const auto* sender = user_sender_of(msg);
    const InboundFacts facts = facts_of(msg, sender);
    const auto drop = decide(facts, filter_rules_);
    if (!drop) return std::nullopt;
    log_drop(*drop, msg, sender != nullptr ? sender->user_id_ : core::UserId{0}, facts);
    return drop;
}

void TgChannel::handle_new_message(td_api::object_ptr<td_api::message> msg) {
    /* Inbound traffic has ended (stop_accepting()): counted like any other message that was not accepted, so
       the operator sees in the log and the metric what the shutdown cost. */
    if (!accepting_) {
        tel::Info("channel_tg: dropped — shutting down chat={} msg={}", msg->chat_id_, msg->id_);
        if (!msg->is_outgoing_) telemetry_->message_received(core::ReceiveStatus::filtered);
        return;
    }
    /* What the message carries beyond text, read once: the filter decided on it above and the published event carries
       the same attachment. */
    const auto media = media_of(*msg);
    if (const auto drop = accept_message(*msg)) {
        /* A medium that arrived and was refused is counted by kind as well: the family answers "how much media, and
           how much of it was answered", and the DropReason's own line names which reason it was. */
        if (media) telemetry_->media_received(media->kind, core::MediaStatus::dropped);
        if (!msg->is_outgoing_) telemetry_->message_received(core::ReceiveStatus::filtered);
        return;
    }

    /* Text, unless the message carries a medium this build answers: a voice note and an image carry no text of their
       own, and their words are their feature's — the transcript, the description (RULE-CHAT-13, RULE-CHAT-14). */
    std::string text;
    if (!media) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the policy checked text
        const auto& text_content = static_cast<const td_api::messageText&>(*msg->content_);
        text = text_content.text_ ? text_content.text_->text_ : "";
        if (text.empty()) {
            tel::Warn("channel_tg: dropped — empty text chat={} msg={}", msg->chat_id_, msg->id_);
            telemetry_->message_received(core::ReceiveStatus::filtered);
            return;
        }
    }

    /* Throttle before any side effect: no read receipt, no bus event, no reply for flooders. */
    /* Unconditional: the policy dropped every sender that is not a user, so the sender is a user. */
    const auto sender_uid = user_sender_of(*msg)->user_id_;
    if (const auto cooldown = sender_limiter_.allow(sender_uid)) {
        tel::Warn("channel_tg: rate limit — dropped message sender_uid={} cooldown={}ms", sender_uid,
                  cooldown->count());
        telemetry_->message_received(core::ReceiveStatus::filtered);
        return;
    }

    const TraceId tid = trace_id_fn_();
    tel::Info("channel_tg: accepted msg chat={} msg={} trace={} text_len={} has_media={}", msg->chat_id_, msg->id_, tid,
              text.size(), media.has_value());

    core::channel::MessageReceivedEvent evt;
    evt.trace_id = tid;
    evt.message.chat_id = msg->chat_id_;
    evt.message.message_id = msg->id_;
    /* Unconditional: the policy dropped every sender that is not a user, so sender_uid is a UserId. */
    evt.message.sender_user_id = sender_uid;
    evt.message.received_at = std::chrono::sys_seconds{std::chrono::seconds{msg->date_}};
    evt.message.text = text;
    evt.message.attachment = media;
    /* A forwarded text post is marked here, where TDLib's own fact still is: the words are a third party's, and the mark
       is what makes the writer store the kind and the prompt frame them. Scoped to text — a forwarded photo or voice
       note is read as that medium, never as third-party words. */
    evt.message.forwarded = !media && msg->forward_info_ != nullptr;

    /* Mark as viewed — tells Telegram we've read the message; fire-and-forget */
    tel::Trace("channel_tg: view_messages chat={} msg={}", msg->chat_id_, msg->id_);
    auto view_req = td_api::make_object<td_api::viewMessages>();
    view_req->chat_id_ = msg->chat_id_;
    view_req->message_ids_.push_back(msg->id_);
    view_req->force_read_ = true;
    send_request(RequestKind::view_messages, tid, msg->chat_id_, std::move(view_req));

    /* Recorded only once the publish went through: a bus that refused the event has not delivered the message, so the
       same message arriving again must still be answerable instead of looking like a duplicate. */
    bus_->publish(evt);
    seen_.record(msg->chat_id_, msg->id_, now());
    telemetry_->message_received(core::ReceiveStatus::accepted);
    telemetry_->chat_active(msg->chat_id_);
    if (media) telemetry_->media_received(media->kind, core::MediaStatus::accepted);
    tel::Debug("channel_tg: published MessageReceivedEvent trace={}", tid);
}

} // namespace aw::smlq_sfw::channel_tg
