/** @file test_management_moderation.cpp A chat's member status through the owner-command path: a mute and a ban behind
    the confirmation, the owner refused as a member, and a chat the account does not administer refused before the
    request — over the real receive loop and the fake TDLib */

/* RULE-ACCESS-08's moderation half: every case starts a coroutine of the channel's management half, scripts the two
   answers TDLib gives (the account's own status, then the status change), and reads what the caller, the audit store, the
   counters and the lines got. */

#include "fixtures/fixture.hpp"

#include "core/channel/management.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>
#include <spdlog/common.h>
#include <td/telegram/td_api.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace core = aw::smlq_sfw::core;
namespace td_api = td::td_api;

namespace {

using channel_tg_test::Fixture;
using channel_tg_test::kFriend;
using channel_tg_test::kHusband;
using channel_tg_test::kSelf;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;

/* The chat a moderation acts in: one Telegram already knows, and the id every row and request carries. */
constexpr core::ChatId kGroup = 900;

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* One moderation: the chat is the command's target and the member the command's own argument, as the seam fixes them. */
core::SetChatMemberStatusCommand moderation_command(std::string key, core::UserId member,
                                                    core::MemberModeration moderation, std::string nonce = {}) {
    return core::SetChatMemberStatusCommand{
        .command = core::ManagementCommand{.trace_id = trace(),
                                           .actor = kHusband,
                                           .op = core::ManagementOp::set_chat_member_status,
                                           .target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat,
                                                                            .id = kGroup},
                                           .trigger_chat_id = 0,
                                           .idempotency_key = std::move(key),
                                           .confirmation_nonce = std::move(nonce)},
        .user_id = member,
        .moderation = moderation};
}

/* What TDLib answers getChatMember with: the member Telegram named, and the status it gave them. */
td_api::object_ptr<td_api::chatMember> member_with(td_api::object_ptr<td_api::ChatMemberStatus> status) {
    return td_api::make_object<td_api::chatMember>(td_api::make_object<td_api::messageSenderUser>(kSelf), std::string{},
                                                   0, 0, std::move(status));
}

} // namespace

/* A mute and a ban are destructive, so each waits for its second step: the call without a nonce opens one and sends
   nothing, and the confirmed call asks the chat for the account's own status before it changes the member's. */
TEST_CASE("channel_tg: a mute and a ban are confirmation-gated and audited",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;
    /* The account's own id, as getMe reports it: getChatMember asks the chat by it. */
    f.set_self(kSelf);

    const auto opening =
        f.management->set_member_status(moderation_command("cmd:mute", kFriend, core::MemberModeration::mute)).result();
    REQUIRE(opening.status == core::ManagementStatus::refused);
    REQUIRE(opening.code == "confirmation_required");
    REQUIRE(opening.confirmation.has_value());
    REQUIRE(f.count_sent(td_api::getChatMember::ID) == 0);
    REQUIRE(f.count_sent(td_api::setChatMemberStatus::ID) == 0);
    REQUIRE(f.audit->rows.empty());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto mute_nonce = opening.confirmation->nonce;

    auto muting = f.management->set_member_status(
        moderation_command("cmd:mute", kFriend, core::MemberModeration::mute, mute_nonce));
    REQUIRE(f.td->wait_for_function(td_api::getChatMember::ID, kWait));
    REQUIRE(f.td->with_request<td_api::getChatMember>([](const td_api::getChatMember& request) {
        if (request.member_id_ == nullptr || request.member_id_->get_id() != td_api::messageSenderUser::ID)
            return false;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was checked
        const auto& member = static_cast<const td_api::messageSenderUser&>(*request.member_id_);
        return request.chat_id_ == kGroup && member.user_id_ == kSelf;
    }));
    /* The chat's creator administers it by being it. */
    f.td->respond<td_api::getChatMember>(
        member_with(td_api::make_object<td_api::chatMemberStatusCreator>(false, true)));
    REQUIRE(f.td->wait_for_function(td_api::setChatMemberStatus::ID, kWait));
    REQUIRE(f.td->with_request<td_api::setChatMemberStatus>([](const td_api::setChatMemberStatus& request) {
        if (request.member_id_ == nullptr || request.member_id_->get_id() != td_api::messageSenderUser::ID ||
            request.status_ == nullptr || request.status_->get_id() != td_api::chatMemberStatusRestricted::ID) {
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the ids were checked
        const auto& member = static_cast<const td_api::messageSenderUser&>(*request.member_id_);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the type was checked
        const auto& restricted = static_cast<const td_api::chatMemberStatusRestricted&>(*request.status_);
        /* A mute keeps the member in the chat, bars every right to write, and has no date: until the owner lifts it. */
        return request.chat_id_ == kGroup && member.user_id_ == kFriend && restricted.is_member_ &&
               restricted.restricted_until_date_ == 0 && restricted.permissions_ != nullptr &&
               !restricted.permissions_->can_send_basic_messages_ && !restricted.permissions_->can_send_photos_;
    }));
    f.td->respond<td_api::setChatMemberStatus>(td_api::make_object<td_api::ok>());

    const auto muted = muting.result();
    REQUIRE(muted.status == core::ManagementStatus::applied);
    REQUIRE(muted.code.empty());
    REQUIRE(f.audit->rows.size() == 1);
    const auto& row = f.audit->rows.at(0);
    REQUIRE(row.op == core::ManagementOp::set_chat_member_status);
    /* The row names the chat it acts in; the member is the command's argument, in the line below and not in the row. */
    REQUIRE(row.target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(row.target.id == kGroup);
    REQUIRE(row.confirmation_id == mute_nonce);
    REQUIRE(row.status == core::AuditStatus::applied);
    REQUIRE(f.telemetry->permission_denied_count() == 0);
    REQUIRE(core::is_group_op(core::ManagementOp::set_chat_member_status));
    const auto line = logs.line_containing(spdlog::level::info, "moderation applied");
    REQUIRE(line.contains(fmt::format("chat={} member={} op=mute", kGroup, kFriend)));

    /* A ban is the same two steps a little later: the chat's quota and the method's budget are the operation's own, so
       the clock moves past both before the second moderation of one chat, and the requests recorded so far are
       forgotten so the next answer is the ban's. */
    f.td->clear_sent();
    f.clock->advance(std::chrono::milliseconds{30000});
    const auto banning =
        f.management->set_member_status(moderation_command("cmd:ban", kFriend, core::MemberModeration::ban)).result();
    REQUIRE(banning.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto ban_nonce = banning.confirmation->nonce;

    auto banning_call =
        f.management->set_member_status(moderation_command("cmd:ban", kFriend, core::MemberModeration::ban, ban_nonce));
    REQUIRE(f.td->wait_for_function(td_api::getChatMember::ID, kWait));
    /* An administrator administers the chat by the rights the chat granted. */
    f.td->respond<td_api::getChatMember>(member_with(td_api::make_object<td_api::chatMemberStatusAdministrator>(
        false, td_api::make_object<td_api::chatAdministratorRights>())));
    REQUIRE(f.td->wait_for_function(td_api::setChatMemberStatus::ID, kWait));
    REQUIRE(f.td->with_request<td_api::setChatMemberStatus>([](const td_api::setChatMemberStatus& request) {
        if (request.member_id_ == nullptr || request.member_id_->get_id() != td_api::messageSenderUser::ID ||
            request.status_ == nullptr || request.status_->get_id() != td_api::chatMemberStatusBanned::ID) {
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the type was checked
        const auto& banned = static_cast<const td_api::chatMemberStatusBanned&>(*request.status_);
        return banned.banned_until_date_ == 0;
    }));
    f.td->respond<td_api::setChatMemberStatus>(td_api::make_object<td_api::ok>());
    REQUIRE(banning_call.result().status == core::ManagementStatus::applied);
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::set_chat_member_status);
    REQUIRE(f.audit->rows.at(1).confirmation_id == ban_nonce);
}

/* The owner is never moderated: it is the rule no chat's administration can grant past, so the confirmed call is refused
   before either request, counted as the permission refusal it is, and the row records the code. */
TEST_CASE("channel_tg: the owner is never moderated", "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    const auto opening =
        f.management->set_member_status(moderation_command("cmd:owner", kHusband, core::MemberModeration::ban))
            .result();
    REQUIRE(opening.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    const auto refused =
        f.management->set_member_status(moderation_command("cmd:owner", kHusband, core::MemberModeration::ban, nonce))
            .result();
    REQUIRE(refused.status == core::ManagementStatus::failed);
    REQUIRE(refused.code == "invalid_operation");
    /* Neither request was sent: the rule is checked before the chat is even asked. */
    REQUIRE(f.count_sent(td_api::getChatMember::ID) == 0);
    REQUIRE(f.count_sent(td_api::setChatMemberStatus::ID) == 0);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "invalid_operation");
    REQUIRE(f.telemetry->permission_denied_count() == 1);
    const auto line = logs.line_containing(spdlog::level::warn, "the owner is never moderated");
    REQUIRE(line.contains(fmt::format("chat={} member={} op=ban", kGroup, kHusband)));
    REQUIRE(line.contains("RULE-ACCESS-08"));
}

/* A chat the account does not administer is refused before setChatMemberStatus: the status getChatMember answers decides,
   and anything but a creator or an administrator buys no request. */
TEST_CASE("channel_tg: a moderation needs the chat's administration", "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;
    f.set_self(kSelf);

    const auto opening =
        f.management->set_member_status(moderation_command("cmd:no-rights", kFriend, core::MemberModeration::mute))
            .result();
    REQUIRE(opening.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    auto refused_call = f.management->set_member_status(
        moderation_command("cmd:no-rights", kFriend, core::MemberModeration::mute, nonce));
    REQUIRE(f.td->wait_for_function(td_api::getChatMember::ID, kWait));
    /* An ordinary member: the account is in the chat and administers nothing. */
    f.td->respond<td_api::getChatMember>(member_with(td_api::make_object<td_api::chatMemberStatusMember>(0)));

    const auto refused = refused_call.result();
    REQUIRE(refused.status == core::ManagementStatus::failed);
    REQUIRE(refused.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::setChatMemberStatus::ID) == 0);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).code == "invalid_operation");
    REQUIRE(f.telemetry->permission_denied_count() == 1);
    const auto line = logs.line_containing(spdlog::level::warn, "the account does not administer the chat");
    REQUIRE(line.contains(fmt::format("chat={} member={} op=mute", kGroup, kFriend)));
    REQUIRE(line.contains("RULE-ACCESS-08"));
}
