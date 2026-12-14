/** @file channel_management_messages.cpp A chat's messages: the pin, the delete, the edit, the forward and the send —
    each a typed command of the one owner path, acting inside the chat the command came from */

#include "management/channel_management.hpp"

#include "management/value_checks.hpp"

#include "core/error.hpp"

#include <fmt/core.h>

#include <expected>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace tasks = aw::tpl::threading::tasks;

/* The one type an answer is read as: a request has a returning type of its own, and anything else is a protocol surprise
   this class refuses rather than casts. */
template <typename Result>
[[nodiscard]] const Result* as_result(const td_api::Object& object) {
    if (object.get_id() != Result::ID) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
    return &static_cast<const Result&>(object);
}

/* An answer of the wrong type is a protocol surprise, under the request's own failure code. */
[[nodiscard]] core::Error shape_error(RequestKind kind, const core::TraceId& trace_id, const td_api::Object& object,
                                      std::int32_t expected) {
    return core::Error{
        request_error_code(kind),
        fmt::format("{} answered with result_id={} instead of {}", request_name(kind), object.get_id(), expected),
        trace_id};
}

} // namespace

/* ----- the chat's messages: the ids and the text checked here first, then the one request Telegram changes them with */

tasks::Task<std::expected<void, core::Error>> ChannelManagement::pin(core::TraceId trace_id, core::ChatId chat_id,
                                                                     core::MessageId message_id) {
    if (message_id <= 0) co_return value_refused("message", "a message id is positive", trace_id);
    /* A pinned message is not a notification in its own right: the owner's command says "keep this one", and the chat
       reads it on its next look. `only_for_self` is false — the pin is the chat's, not this client's. */
    auto answer = co_await request(RequestKind::pin_message, trace_id,
                                   td_api::make_object<td_api::pinChatMessage>(chat_id, message_id, false, false));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::pin_message, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>>
ChannelManagement::remove_messages(core::TraceId trace_id, core::ChatId chat_id, std::vector<core::MessageId> ids) {
    if (auto problem = ids_problem(ids); problem.has_value()) {
        co_return value_refused("messages", std::move(*problem), trace_id);
    }
    td_api::array<td_api::int53> deleting;
    deleting.reserve(ids.size());
    for (const auto id : ids)
        deleting.push_back(id);
    /* `revoke` is Telegram's delete-for-everyone: the owner's delete removes the messages from the chat, not from this
       one client's view of it. */
    auto answer = co_await request(RequestKind::delete_messages, trace_id,
                                   td_api::make_object<td_api::deleteMessages>(chat_id, std::move(deleting), true));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::delete_messages, trace_id, **answer, td_api::ok::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::rewrite(core::TraceId trace_id, core::ChatId chat_id,
                                                                         core::MessageId message_id, std::string text) {
    if (message_id <= 0) co_return value_refused("message", "a message id is positive", trace_id);
    if (auto problem = text_problem(text); problem.has_value()) {
        co_return value_refused("text", std::move(*problem), trace_id);
    }
    auto content = td_api::make_object<td_api::inputMessageText>();
    content->text_ = td_api::make_object<td_api::formattedText>();
    content->text_->text_ = std::move(text);
    auto answer = co_await request(
        RequestKind::edit_message_text, trace_id,
        td_api::make_object<td_api::editMessageText>(chat_id, message_id, nullptr, std::move(content)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::message>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::edit_message_text, trace_id, **answer, td_api::message::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::forward(core::TraceId trace_id,
                                                                         core::ChatId from_chat_id,
                                                                         core::ChatId to_chat_id,
                                                                         std::vector<core::MessageId> ids) {
    if (auto problem = ids_problem(ids); problem.has_value()) {
        co_return value_refused("messages", std::move(*problem), trace_id);
    }
    td_api::array<td_api::int53> forwarding;
    forwarding.reserve(ids.size());
    for (const auto id : ids)
        forwarding.push_back(id);
    /* Not a copy: the messages go as forwards, attributed to the chat they came from. The topic and the options are
       TDLib's defaults, and no caption is removed or added. */
    auto answer =
        co_await request(RequestKind::forward_messages, trace_id,
                         td_api::make_object<td_api::forwardMessages>(to_chat_id, nullptr, from_chat_id,
                                                                      std::move(forwarding), nullptr, false, false));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::messages>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::forward_messages, trace_id, **answer, td_api::messages::ID));
    }
    co_return std::expected<void, core::Error>{};
}

tasks::Task<std::expected<void, core::Error>> ChannelManagement::write(core::TraceId trace_id, core::ChatId chat_id,
                                                                       std::string text,
                                                                       core::MessageId reply_to_message_id) {
    if (reply_to_message_id < 0) co_return value_refused("reply", "a message id is positive", trace_id);
    if (auto problem = text_problem(text); problem.has_value()) {
        co_return value_refused("text", std::move(*problem), trace_id);
    }
    td_api::object_ptr<td_api::InputMessageReplyTo> reply;
    if (reply_to_message_id > 0) {
        /* Replying to one message of the chat the command came from — the gate refused any other chat already. */
        reply = td_api::make_object<td_api::inputMessageReplyToMessage>(reply_to_message_id, nullptr, 0, std::string{});
    }
    auto content = td_api::make_object<td_api::inputMessageText>();
    content->text_ = td_api::make_object<td_api::formattedText>();
    content->text_->text_ = std::move(text);
    auto answer = co_await request(RequestKind::management_send, trace_id,
                                   td_api::make_object<td_api::sendMessage>(chat_id, nullptr, std::move(reply), nullptr,
                                                                            nullptr, std::move(content)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::message>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::management_send, trace_id, **answer, td_api::message::ID));
    }
    co_return std::expected<void, core::Error>{};
}

/* ----- the command path: the method fixes the operation, and the gate checks the chat scope before a nonce ----- */

/* Each action is a closure over this frame's own locals, which are alive for as long as the gate awaits it: the trace and
   the command's payload are named by reference there, because a closure that copied a text into a std::function would need
   a copy that may throw. The copy into the request itself is made where it is needed. */
tasks::Task<core::ManagementResponse> ChannelManagement::pin_message(core::PinMessageCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::pin_message;
    const auto trace = command.trace_id;
    const auto chat_id = command.target.id;
    const auto message_id = call.message_id;
    co_return co_await gate_->run(std::move(command),
                                  [this, &trace, chat_id, message_id] { return pin(trace, chat_id, message_id); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::delete_messages(core::DeleteMessagesCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::delete_messages;
    const auto trace = command.trace_id;
    const auto chat_id = command.target.id;
    auto ids = std::move(call.message_ids);
    co_return co_await gate_->run(std::move(command),
                                  [this, &trace, chat_id, &ids] { return remove_messages(trace, chat_id, ids); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::edit_message_text(core::EditMessageTextCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::edit_message_text;
    const auto trace = command.trace_id;
    const auto chat_id = command.target.id;
    const auto message_id = call.message_id;
    auto text = std::move(call.text);
    co_return co_await gate_->run(std::move(command), [this, &trace, chat_id, message_id, &text] {
        return rewrite(trace, chat_id, message_id, text);
    });
}

/* A forward is the one message operation whose `target` is not the trigger chat: its messages are read from the chat the
   command came from and land in the chat it names, which the gate lets differ. */
tasks::Task<core::ManagementResponse> ChannelManagement::forward_messages(core::ForwardMessagesCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::forward_messages;
    const auto trace = command.trace_id;
    const auto to_chat_id = command.target.id;
    const auto from_chat_id = command.trigger_chat_id;
    auto ids = std::move(call.message_ids);
    co_return co_await gate_->run(std::move(command), [this, &trace, from_chat_id, to_chat_id, &ids] {
        return forward(trace, from_chat_id, to_chat_id, ids);
    });
}

tasks::Task<core::ManagementResponse> ChannelManagement::send_message(core::SendMessageCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::send_message;
    const auto trace = command.trace_id;
    const auto chat_id = command.target.id;
    const auto reply_to = call.reply_to_message_id;
    auto text = std::move(call.text);
    co_return co_await gate_->run(
        std::move(command), [this, &trace, chat_id, &text, reply_to] { return write(trace, chat_id, text, reply_to); });
}

} // namespace aw::smlq_sfw::channel_tg
