/** @file channel_management_groups.cpp The account's membership of a chat: a join, a leave and the making of a group or a
    channel — each a typed command of the one owner path, and the public search that finds the chat a join names */

#include "management/channel_management.hpp"

#include "management/answers.hpp"
#include "management/value_checks.hpp"

#include "core/error.hpp"

#include <fmt/core.h>
#include <td/telegram/td_api.h>

#include <algorithm>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace tasks = aw::tpl::threading::tasks;
namespace channel = aw::smlq_sfw::core::channel;

/* TDLib's own "no automatic deletion": the creation's one timing argument, which the owner's command does not carry. */
constexpr std::int32_t kNoAutoDelete = 0;

} // namespace

/* ----- the operations themselves: the value checks first, then the one request, and no log of the title ----- */

tasks::Task<std::expected<management_answer, core::Error>> ChannelManagement::join(core::TraceId trace_id,
                                                                                   core::ChatId chat_id) {
    if (chat_id <= 0) co_return value_refused("chat", "the chat's id is positive", trace_id);
    auto answer = co_await request(RequestKind::join_chat, trace_id, td_api::make_object<td_api::joinChat>(chat_id));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    const auto result_id = (**answer).get_id();
    /* Telegram answers what became of the request: the account is in the chat, or a join request waits for a moderator.
       Both are the operation applied — the owner asked to be let in, and Telegram took the ask. */
    if (result_id == td_api::chatJoinResultSuccess::ID || result_id == td_api::chatJoinResultRequestSent::ID) {
        telemetry_->group_membership_change();
        co_return management_answer{};
    }
    /* A decision the chat's administration makes against the account — declined, or a guard bot whose approval is still
       owed — is the permission the operation lacked; any other shape of answer is a protocol surprise. */
    const auto declined = result_id == td_api::chatJoinResultDeclined::ID ||
                          result_id == td_api::chatJoinResultGuardBotApprovalRequired::ID;
    co_return std::unexpected(core::Error{
        declined ? core::ErrorCode::permission_denied : core::ErrorCode::channel_send_fail,
        fmt::format("joinChat answered result_id={} — the account is not in the chat", result_id), trace_id});
}

tasks::Task<std::expected<management_answer, core::Error>> ChannelManagement::leave(core::TraceId trace_id,
                                                                                    core::ChatId chat_id) {
    if (chat_id <= 0) co_return value_refused("chat", "the chat's id is positive", trace_id);
    auto answer = co_await request(RequestKind::leave_chat, trace_id, td_api::make_object<td_api::leaveChat>(chat_id));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::ok>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::leave_chat, trace_id, **answer, td_api::ok::ID));
    }
    telemetry_->group_membership_change();
    co_return management_answer{};
}

tasks::Task<std::expected<management_answer, core::Error>>
ChannelManagement::create_basic(core::TraceId trace_id, std::string title, std::vector<core::UserId> user_ids) {
    if (auto problem = title_problem(title); problem.has_value()) {
        co_return value_refused("title", std::move(*problem), trace_id);
    }
    if (auto problem = invitees_problem(user_ids); problem.has_value()) {
        co_return value_refused("members", std::move(*problem), trace_id);
    }
    td_api::array<td_api::int53> members;
    members.reserve(user_ids.size());
    for (const auto user_id : user_ids)
        members.push_back(user_id);
    /* The title and the members ride in the one request and in nothing this build records: the audit row names the chat
       Telegram is about to make, whose id nobody knows yet. */
    auto answer = co_await request(
        RequestKind::create_basic_group, trace_id,
        td_api::make_object<td_api::createNewBasicGroupChat>(std::move(members), title, kNoAutoDelete));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::createdBasicGroupChat>(**answer) == nullptr) {
        co_return std::unexpected(
            shape_error(RequestKind::create_basic_group, trace_id, **answer, td_api::createdBasicGroupChat::ID));
    }
    /* The group exists: an invitee Telegram could not add is the answer's own `failed_to_add_members_`, and not the
       operation's failure — the chat the owner confirmed was made. */
    telemetry_->group_membership_change();
    co_return management_answer{};
}

tasks::Task<std::expected<management_answer, core::Error>>
ChannelManagement::create_supergroup(core::TraceId trace_id, std::string title, bool is_channel) {
    if (auto problem = title_problem(title); problem.has_value()) {
        co_return value_refused("title", std::move(*problem), trace_id);
    }
    /* `is_channel` is Telegram's own distinction between a supergroup and a channel; a forum, a location, an import and
       a description are none of them what the owner's command says, so each is the request's empty form. */
    auto answer = co_await request(RequestKind::create_supergroup, trace_id,
                                   td_api::make_object<td_api::createNewSupergroupChat>(
                                       title, false, is_channel, std::string{}, nullptr, kNoAutoDelete, false));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    if (as_result<td_api::chat>(**answer) == nullptr) {
        co_return std::unexpected(shape_error(RequestKind::create_supergroup, trace_id, **answer, td_api::chat::ID));
    }
    telemetry_->group_membership_change();
    co_return management_answer{};
}

/* ----- the read that finds the chat a join names: titles and metadata, bounded and never a message ----- */

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>>
ChannelManagement::search_public_chats(core::TraceId trace_id, std::string query) {
    if (query.empty()) co_return value_refused("query", "a public search names what to look for", trace_id);
    /* TDLib searches its own public directory and answers ids; no type filter is passed, so a supergroup and a channel
       are both found — what the account may join is Telegram's answer, not this side's guess. */
    auto answer = co_await request(RequestKind::search_public_chats, trace_id,
                                   td_api::make_object<td_api::searchPublicChats>(query, nullptr));
    if (!answer) co_return read_failed(RequestKind::search_public_chats, std::move(answer.error()));
    const auto* found = as_result<td_api::chats>(**answer);
    if (found == nullptr) {
        co_return read_failed(RequestKind::search_public_chats,
                              shape_error(RequestKind::search_public_chats, trace_id, **answer, td_api::chats::ID));
    }
    /* One getChat per id, at most channel::kMaxSearchedChats of them — what list_chats and search_chats answer, cut the
       way they are: a title and Telegram's metadata, never a message and never a public chat's own contents. */
    std::vector<channel::ChatInfo> chats;
    chats.reserve(std::min(found->chat_ids_.size(), channel::kMaxSearchedChats));
    for (const auto chat_id : found->chat_ids_) {
        if (chats.size() >= channel::kMaxSearchedChats) break;
        auto info = co_await get_chat(trace_id, chat_id);
        if (!info) co_return std::unexpected(std::move(info.error()));
        chats.push_back(std::move(*info));
    }
    co_return chats;
}

/* ----- the command path: the method fixes the operation and the target, and only the gate runs it ----- */

tasks::Task<core::ManagementResponse> ChannelManagement::join_chat(core::ManagementCommand call) {
    call.op = core::ManagementOp::join_chat;
    const auto trace = call.trace_id;
    const auto chat_id = call.target.id;
    co_return co_await gate_->run(std::move(call), [this, &trace, chat_id] { return join(trace, chat_id); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::leave_chat(core::ManagementCommand call) {
    call.op = core::ManagementOp::leave_chat;
    const auto trace = call.trace_id;
    const auto chat_id = call.target.id;
    co_return co_await gate_->run(std::move(call), [this, &trace, chat_id] { return leave(trace, chat_id); });
}

/* A creation names no chat yet, so its target is the chat Telegram is about to make, id 0 (`needs_target_id`) — the
   audit row's honest value, as a bulk import's target is the list it writes. */
tasks::Task<core::ManagementResponse> ChannelManagement::create_basic_group_chat(core::CreateBasicGroupCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::create_basic_group_chat;
    command.target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat, .id = 0};
    const auto trace = command.trace_id;
    auto title = std::move(call.title);
    auto members = std::move(call.user_ids);
    co_return co_await gate_->run(std::move(command),
                                  [this, &trace, &title, &members] { return create_basic(trace, title, members); });
}

tasks::Task<core::ManagementResponse> ChannelManagement::create_supergroup_chat(core::CreateSupergroupCommand call) {
    auto command = std::move(call.command);
    command.op = core::ManagementOp::create_supergroup_chat;
    command.target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat, .id = 0};
    const auto trace = command.trace_id;
    auto title = std::move(call.title);
    const auto is_channel = call.is_channel;
    co_return co_await gate_->run(
        std::move(command), [this, &trace, &title, is_channel] { return create_supergroup(trace, title, is_channel); });
}

} // namespace aw::smlq_sfw::channel_tg
