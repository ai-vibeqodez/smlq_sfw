/** @file channel_management_moderation.cpp A chat's member status: a mute and a ban, the two refusals the owner's rule
    and the chat's administration make, and the one `setChatMemberStatus` that survives them */

#include "management/channel_management.hpp"

#include "management/answers.hpp"
#include "management/value_checks.hpp"

#include "core/error.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <td/telegram/td_api.h>

#include <cstdint>
#include <expected>
#include <utility>

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace tasks = aw::tpl::threading::tasks;

/* TDLib's own "no date" for a restriction and for a ban: 0 means the status lasts until the owner lifts it, which is the
   whole of what an owner command says. */
constexpr std::int32_t kForever = 0;

/* Whether what Telegram says the account is in the chat administers it: the creator administers it by being it, and an
   administrator by the rights the chat granted. A member, a restricted one or an absent one does not. */
[[nodiscard]] bool administers(const td_api::ChatMemberStatus& status) {
    return status.get_id() == td_api::chatMemberStatusCreator::ID ||
           status.get_id() == td_api::chatMemberStatusAdministrator::ID;
}

/* The one status object a moderation hands TDLib. A mute keeps the member in the chat and takes every right to write —
   all sixteen false, spelled out rather than left to a default constructor; a ban removes them and bars the way back. */
[[nodiscard]] td_api::object_ptr<td_api::ChatMemberStatus> status_of(core::MemberModeration moderation) {
    switch (moderation) {
    case core::MemberModeration::mute:
        return td_api::make_object<td_api::chatMemberStatusRestricted>(
            true, kForever,
            td_api::make_object<td_api::chatPermissions>(false, false, false, false, false, false, false, false, false,
                                                         false, false, false, false, false, false, false));
    case core::MemberModeration::ban:
        return td_api::make_object<td_api::chatMemberStatusBanned>(kForever);
    }
    return nullptr;
}

} // namespace

tasks::Task<std::expected<management_answer, core::Error>>
ChannelManagement::moderate(core::TraceId trace_id, core::ChatId chat_id, core::UserId user_id,
                            core::MemberModeration moderation) {
    if (chat_id <= 0) co_return value_refused("chat", "the chat's id is positive", trace_id);
    if (user_id <= 0) co_return value_refused("member", "the member's id is positive", trace_id);
    /* The owner is never moderated: no rule of a chat, and no right the account holds there, outranks this one. It is
       checked before a request, answers the rule's name, and counts as the permission refusal it is. */
    if (user_id == owner_) {
        telemetry_->permission_denied();
        telemetry::Warn("channel_tg: moderation refused chat={} member={} op={} rule=RULE-ACCESS-08 — the owner is "
                        "never moderated",
                        chat_id, user_id, core::member_moderation_name(moderation));
        co_return std::unexpected(
            core::Error{core::ErrorCode::invalid_operation, "the owner is never moderated (RULE-ACCESS-08)", trace_id});
    }
    /* `getChatMember` asks by the account's own id, which the roster learns from getMe; a session that has not reported
       it yet cannot answer, and the operation fails rather than asking about user 0. */
    const auto self = self_();
    if (self <= 0) {
        co_return std::unexpected(
            core::Error{core::ErrorCode::channel_query_fail, "the account's own id is not known yet", trace_id});
    }
    auto answer = co_await request(
        RequestKind::get_chat_member, trace_id,
        td_api::make_object<td_api::getChatMember>(chat_id, td_api::make_object<td_api::messageSenderUser>(self)));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    const auto* member = as_result<td_api::chatMember>(**answer);
    if (member == nullptr) {
        co_return std::unexpected(
            shape_error(RequestKind::get_chat_member, trace_id, **answer, td_api::chatMember::ID));
    }
    /* The chat must administer itself through this account: anything but a creator or an administrator is refused here,
       before `setChatMemberStatus`, with the chat, the member and the operation named and the rule's name with them. */
    if (member->status_ == nullptr || !administers(*member->status_)) {
        telemetry_->permission_denied();
        telemetry::Warn("channel_tg: moderation refused chat={} member={} op={} rule=RULE-ACCESS-08 — the account does "
                        "not administer the chat",
                        chat_id, user_id, core::member_moderation_name(moderation));
        co_return std::unexpected(core::Error{core::ErrorCode::invalid_operation,
                                              "the account does not administer the chat (RULE-ACCESS-08)", trace_id});
    }
    auto changed =
        co_await request(RequestKind::set_chat_member_status, trace_id,
                         td_api::make_object<td_api::setChatMemberStatus>(
                             chat_id, td_api::make_object<td_api::messageSenderUser>(user_id), status_of(moderation)));
    if (!changed) co_return std::unexpected(std::move(changed.error()));
    if (as_result<td_api::ok>(**changed) == nullptr) {
        co_return std::unexpected(
            shape_error(RequestKind::set_chat_member_status, trace_id, **changed, td_api::ok::ID));
    }
    /* The chat, the member and the operation — and never a name of theirs, a message of theirs or a word they wrote. */
    telemetry::Info("channel_tg: moderation applied chat={} member={} op={}", chat_id, user_id,
                    core::member_moderation_name(moderation));
    co_return management_answer{};
}

/* The command path: the method fixes the operation, the chat is the target and the member the command's own argument. */
tasks::Task<core::ManagementResponse> ChannelManagement::set_member_status(core::SetChatMemberStatusCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::set_chat_member_status;
    const auto trace = command.trace_id;
    const auto chat_id = command.target.id;
    const auto user_id = call.user_id;
    const auto moderation = call.moderation;
    co_return co_await gate_->run(std::move(command), [this, &trace, chat_id, user_id, moderation] {
        return moderate(trace, chat_id, user_id, moderation);
    });
}

} // namespace aw::smlq_sfw::channel_tg
