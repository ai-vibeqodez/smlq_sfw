/** @file test_management_messages.cpp A chat's messages through the owner-command path: the pin, the delete, the edit,
    the forward and the send — over the real receive loop and the fake TDLib */

/* RULE-ACCESS-08's message operations, over the session's own path: every case starts a coroutine of the channel's
   management half, scripts what TDLib answers, and reads what the caller and the audit store got. What the cases pin is
   the operation, not the plumbing: one TDLib request, one audit row naming the chat, the destructive four confirmed, the
   ids and the text in the request alone, and an operation naming another chat refused before anything is built. */

#include "fixtures/fixture.hpp"

#include "core/channel/management.hpp"

#include <catch2/catch_test_macros.hpp>

#include <spdlog/common.h>
#include <td/telegram/td_api.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace core = aw::smlq_sfw::core;
namespace td_api = td::td_api;

namespace {

using channel_tg_test::Fixture;
using channel_tg_test::kChat;
using channel_tg_test::kHusband;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;

/* A chat the command names but did not come from: a forward's destination, and the chat a scope refusal is about. */
constexpr core::ChatId kOtherChat = 501;

/* The trace every case drives its operation under: a fresh string per use, so nothing is initialised at static time. */
core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* A command for one message operation: the owner's, one key, the nonce on the second call. `acts_in` is the chat it acts
   in and `came_from` the chat the owner typed the command in — the same one, except for a forward. */
core::ManagementCommand command(core::ManagementOp op, std::string key, core::ChatId acts_in = kChat,
                                core::ChatId came_from = kChat, std::string nonce = {}) {
    return core::ManagementCommand{
        .trace_id = trace(),
        .actor = kHusband,
        .op = op,
        .target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat, .id = acts_in},
        .trigger_chat_id = came_from,
        .idempotency_key = std::move(key),
        .confirmation_nonce = std::move(nonce)};
}

core::PinMessageCommand pin_command(std::string key, core::MessageId message_id) {
    return core::PinMessageCommand{.command = command(core::ManagementOp::pin_message, std::move(key)),
                                   .message_id = message_id};
}

core::DeleteMessagesCommand delete_command(std::string key, std::vector<core::MessageId> ids, core::ChatId chat = kChat,
                                           std::string nonce = {}) {
    return core::DeleteMessagesCommand{
        .command = command(core::ManagementOp::delete_messages, std::move(key), chat, kChat, std::move(nonce)),
        .message_ids = std::move(ids)};
}

core::EditMessageTextCommand edit_command(std::string key, core::MessageId message_id, std::string text,
                                          std::string nonce = {}) {
    return core::EditMessageTextCommand{
        .command = command(core::ManagementOp::edit_message_text, std::move(key), kChat, kChat, std::move(nonce)),
        .message_id = message_id,
        .text = std::move(text)};
}

core::ForwardMessagesCommand forward_command(std::string key, std::vector<core::MessageId> ids, core::ChatId acts_in,
                                             std::string nonce = {}) {
    return core::ForwardMessagesCommand{
        .command = command(core::ManagementOp::forward_messages, std::move(key), acts_in, kChat, std::move(nonce)),
        .message_ids = std::move(ids)};
}

core::SendMessageCommand send_command(std::string key, std::string text, core::MessageId reply_to) {
    return core::SendMessageCommand{.command = command(core::ManagementOp::send_message, std::move(key)),
                                    .text = std::move(text),
                                    .reply_to_message_id = reply_to};
}

/* No line the channel wrote carries `text`: the redaction rule a message's words are held to. */
bool no_line_carries(const LogCapture& logs, std::string_view text) {
    return std::ranges::none_of(logs.lines(), [text](const std::string& line) { return line.contains(text); });
}

} // namespace

/* Pinning and sending are the two message operations the owner's own command confirms: the first call runs, one request
   each, one row naming the chat, and the sending command's reply-to metadata travels in that request alone. */
TEST_CASE("channel_tg: a pin and a reply are one message request on the owner's command",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    /* A pin is reversible, so it runs at once: no nonce, no second call, and the answer carries nothing to repeat. */
    auto pinning = f.management->pin_message(pin_command("cmd:pin", 7001));
    REQUIRE(f.td->wait_for_function(td_api::pinChatMessage::ID, kWait));
    f.td->respond<td_api::pinChatMessage>(td_api::make_object<td_api::ok>());
    const auto pinned = pinning.result();
    REQUIRE(pinned.status == core::ManagementStatus::applied);
    REQUIRE(pinned.code.empty());
    REQUIRE_FALSE(pinned.confirmation.has_value());
    REQUIRE(f.td->with_request<td_api::pinChatMessage>([](const td_api::pinChatMessage& request) {
        return request.chat_id_ == kChat && request.message_id_ == 7001 && !request.disable_notification_ &&
               !request.only_for_self_;
    }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::pin_message);
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(f.audit->rows.at(0).target.id == kChat);
    REQUIRE(f.audit->rows.at(0).confirmation_id.empty());
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* A send with reply-to metadata: the same one request, the text and the message it answers in the request, and the
       words in no line the channel wrote. */
    const std::string text = "a message the owner dictated";
    auto writing = f.management->send_message(send_command("cmd:reply", text, 7002));
    REQUIRE(f.td->wait_for_function(td_api::sendMessage::ID, kWait));
    f.td->respond<td_api::sendMessage>(f.make_msg(kChat, channel_tg_test::kSelf, text, true));
    REQUIRE(writing.result().status == core::ManagementStatus::applied);
    REQUIRE(f.td->with_request<td_api::sendMessage>([&](const td_api::sendMessage& request) {
        if (request.chat_id_ != kChat || request.reply_to_ == nullptr) return false;
        if (request.reply_to_->get_id() != td_api::inputMessageReplyToMessage::ID) return false;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was checked
        const auto& reply = static_cast<const td_api::inputMessageReplyToMessage&>(*request.reply_to_);
        if (reply.message_id_ != 7002) return false;
        if (request.input_message_content_ == nullptr ||
            request.input_message_content_->get_id() != td_api::inputMessageText::ID) {
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — the id was checked above
        const auto& content = static_cast<const td_api::inputMessageText&>(*request.input_message_content_);
        return content.text_ != nullptr && content.text_->text_ == text;
    }));
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::send_message);
    REQUIRE(f.audit->rows.at(1).target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(f.audit->rows.at(1).target.id == kChat);
    REQUIRE(f.audit->rows.at(1).status == core::AuditStatus::applied);
    REQUIRE(no_line_carries(logs, text));

    /* Both are counted once, applied: the message family's series, never the account's. */
    const auto events = f.telemetry->management();
    REQUIRE(events.size() == 2);
    REQUIRE(events.at(0).first == core::ManagementOp::pin_message);
    REQUIRE(events.at(0).second == core::ManagementStatus::applied);
    REQUIRE(events.at(1).first == core::ManagementOp::send_message);
    REQUIRE(events.at(1).second == core::ManagementStatus::applied);
}

/* A delete is destructive: the first call opens the confirmation and sends nothing, the one carrying the nonce deletes
   the chat's messages for everyone, and a retried key answers from the row — the delete cannot happen twice. */
TEST_CASE("channel_tg: a delete runs once and a retried key sends nothing",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto opening = f.management->delete_messages(delete_command("cmd:delete", {7003, 7004}));
    const auto asked = opening.result();
    REQUIRE(asked.status == core::ManagementStatus::refused);
    REQUIRE(asked.code == "confirmation_required");
    REQUIRE(f.count_sent(td_api::deleteMessages::ID) == 0);
    REQUIRE(f.audit->rows.empty());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = asked.confirmation->nonce;

    auto deleting = f.management->delete_messages(delete_command("cmd:delete", {7003, 7004}, kChat, nonce));
    REQUIRE(f.td->wait_for_function(td_api::deleteMessages::ID, kWait));
    f.td->respond<td_api::deleteMessages>(td_api::make_object<td_api::ok>());
    const auto deleted = deleting.result();
    REQUIRE(deleted.status == core::ManagementStatus::applied);
    /* One request, delete-for-everyone, exactly the messages the command named. */
    REQUIRE(f.td->with_request<td_api::deleteMessages>([](const td_api::deleteMessages& request) {
        return request.chat_id_ == kChat && request.revoke_ && request.message_ids_.size() == 2 &&
               request.message_ids_.at(0) == 7003 && request.message_ids_.at(1) == 7004;
    }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::delete_messages);
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(f.audit->rows.at(0).target.id == kChat);
    REQUIRE(f.audit->rows.at(0).confirmation_id == nonce);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* The same key again — a retry whose first outcome is unknown — answers from the row and sends nothing more. */
    const auto again = f.management->delete_messages(delete_command("cmd:delete", {7003, 7004}, kChat, nonce)).result();
    REQUIRE(again.status == core::ManagementStatus::applied);
    REQUIRE(f.count_sent(td_api::deleteMessages::ID) == 1);
    REQUIRE(f.audit->rows.size() == 1);

    /* A nonce this build never issued is refused, and nothing is deleted. The method's budget refilled by then. */
    f.clock->advance(std::chrono::seconds{15});
    const auto lapsed =
        f.management->delete_messages(delete_command("cmd:lapsed", {7005}, kChat, "ffffffffffffffff")).result();
    REQUIRE(lapsed.status == core::ManagementStatus::refused);
    REQUIRE(lapsed.code == "confirmation_expired");
    REQUIRE(f.count_sent(td_api::deleteMessages::ID) == 1);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "confirmation is expired").empty());
}

/* The edit and the forward are the two destructive operations that name messages the send does not: the edit rewrites
   one message's text, the forward reads the trigger chat's messages and lands them in the chat the command names. */
TEST_CASE("channel_tg: an edit and a forward land in the chats the command names",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    /* The edit's new text: one request, the message the command named, and the words in no line. */
    const std::string rewritten = "a second way of saying it";
    auto edit_opening = f.management->edit_message_text(edit_command("cmd:edit", 7006, rewritten));
    const auto edit_asked = edit_opening.result();
    REQUIRE(edit_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto edit_nonce = edit_asked.confirmation->nonce;
    auto editing = f.management->edit_message_text(edit_command("cmd:edit", 7006, rewritten, edit_nonce));
    REQUIRE(f.td->wait_for_function(td_api::editMessageText::ID, kWait));
    f.td->respond<td_api::editMessageText>(f.make_msg(kChat, channel_tg_test::kSelf, rewritten, true));
    REQUIRE(editing.result().status == core::ManagementStatus::applied);
    REQUIRE(f.td->with_request<td_api::editMessageText>([&](const td_api::editMessageText& request) {
        if (request.chat_id_ != kChat || request.message_id_ != 7006) return false;
        if (request.input_message_content_ == nullptr ||
            request.input_message_content_->get_id() != td_api::inputMessageText::ID) {
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — the id was checked above
        const auto& content = static_cast<const td_api::inputMessageText&>(*request.input_message_content_);
        return content.text_ != nullptr && content.text_->text_ == rewritten;
    }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::edit_message_text);
    REQUIRE(f.audit->rows.at(0).target.id == kChat);
    REQUIRE(f.audit->rows.at(0).confirmation_id == edit_nonce);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);
    REQUIRE(no_line_carries(logs, rewritten));

    /* The forward: read from the trigger chat, landing in the chat the command names, and it is that chat the row
       names — the one the account's words reached. */
    auto forward_opening = f.management->forward_messages(forward_command("cmd:forward", {7007, 7008}, kOtherChat));
    const auto forward_asked = forward_opening.result();
    REQUIRE(forward_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto forward_nonce = forward_asked.confirmation->nonce;
    auto forwarding =
        f.management->forward_messages(forward_command("cmd:forward", {7007, 7008}, kOtherChat, forward_nonce));
    REQUIRE(f.td->wait_for_function(td_api::forwardMessages::ID, kWait));
    f.td->respond<td_api::forwardMessages>(td_api::make_object<td_api::messages>());
    REQUIRE(forwarding.result().status == core::ManagementStatus::applied);
    REQUIRE(f.td->with_request<td_api::forwardMessages>([](const td_api::forwardMessages& request) {
        return request.chat_id_ == kOtherChat && request.from_chat_id_ == kChat && !request.send_copy_ &&
               request.message_ids_.size() == 2 && request.message_ids_.at(0) == 7007 &&
               request.message_ids_.at(1) == 7008;
    }));
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::forward_messages);
    REQUIRE(f.audit->rows.at(1).target.id == kOtherChat);
    REQUIRE(f.audit->rows.at(1).confirmation_id == forward_nonce);
    REQUIRE(f.audit->rows.at(1).status == core::AuditStatus::applied);
}

/* An operation naming another chat is refused before the store is asked anything, and an unusable value — no text, or
   more messages than one command may name — is refused before the request, one Warn naming the field and never the
   words. */
TEST_CASE("channel_tg: another chat or an unusable value is refused before the request",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    /* A delete aimed at a chat the command did not come from: the gate refuses it, so no nonce is opened, no row is
       claimed and nothing is sent. */
    const auto elsewhere = f.management->delete_messages(delete_command("cmd:elsewhere", {7009}, kOtherChat)).result();
    REQUIRE(elsewhere.status == core::ManagementStatus::refused);
    REQUIRE(elsewhere.code == "invalid_operation");
    REQUIRE_FALSE(elsewhere.confirmation.has_value());
    REQUIRE(f.count_sent(td_api::deleteMessages::ID) == 0);
    REQUIRE(f.audit->rows.empty());

    /* An edit whose text is empty: the confirmation first — the method's own shape is not the text's — then the value
       refused before anything is built, recorded as the failed operation it was. */
    auto edit_opening = f.management->edit_message_text(edit_command("cmd:blank", 7010, ""));
    const auto edit_asked = edit_opening.result();
    REQUIRE(edit_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto edit_nonce = edit_asked.confirmation->nonce;
    const auto blank = f.management->edit_message_text(edit_command("cmd:blank", 7010, "", edit_nonce)).result();
    REQUIRE(blank.status == core::ManagementStatus::failed);
    REQUIRE(blank.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::editMessageText::ID) == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "field=text").empty());

    /* A delete naming one message too many: the same refusal, one Warn naming the field and never the ids. */
    auto delete_opening = f.management->delete_messages(
        delete_command("cmd:many", std::vector<core::MessageId>(core::kMaxMessageIds + 1, 7011)));
    const auto delete_asked = delete_opening.result();
    REQUIRE(delete_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto delete_nonce = delete_asked.confirmation->nonce;
    const auto many =
        f.management
            ->delete_messages(delete_command("cmd:many", std::vector<core::MessageId>(core::kMaxMessageIds + 1, 7011),
                                             kChat, delete_nonce))
            .result();
    REQUIRE(many.status == core::ManagementStatus::failed);
    REQUIRE(many.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::deleteMessages::ID) == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "field=messages").empty());

    /* The two refusals are rows of their own, failed with the code the answer carried. */
    REQUIRE(f.audit->rows.size() == 2);
    for (const auto& row : f.audit->rows) {
        REQUIRE(row.status == core::AuditStatus::failed);
        REQUIRE(row.code == "invalid_operation");
        REQUIRE(row.target.kind == core::ManagementTarget::Kind::chat);
    }
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::edit_message_text);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::delete_messages);
}
