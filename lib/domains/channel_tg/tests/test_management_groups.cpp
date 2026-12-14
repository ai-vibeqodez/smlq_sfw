/** @file test_management_groups.cpp The account's membership of a chat through the owner-command path: a join and a leave
    on the owner's one word, a group or a channel created behind the confirmation, and the public search that finds the
    chat to join — over the real receive loop and the fake TDLib */

/* RULE-ACCESS-08's membership half, over the session's own path: every case starts a coroutine of the channel's
   management half, scripts what TDLib answers, and reads what the caller, the audit store and the counters got. What the
   cases pin is the operation: one TDLib request each, one audit row, a creation only on its nonce, a search that answers
   titles instead of chats and stops at the contract's bound, and a flood wait that pauses the whole account. */

#include "fixtures/fixture.hpp"

#include "core/channel/management.hpp"

#include <catch2/catch_test_macros.hpp>

#include <spdlog/common.h>
#include <td/telegram/td_api.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace td_api = td::td_api;

namespace {

using channel_tg_test::Fixture;
using channel_tg_test::kFriend;
using channel_tg_test::kHusband;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;

/* The chat a membership case names: one Telegram already knows, and the id every request carries. */
constexpr core::ChatId kGroup = 900;

/* The trace every case drives its operation under: a fresh string per use, so nothing is initialised at static time. */
core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* One join or one leave: the chat is the command's target, which is what the method keeps. */
core::ManagementCommand membership_command(std::string key, core::ManagementOp op, std::string nonce = {}) {
    return core::ManagementCommand{.trace_id = trace(),
                                   .actor = kHusband,
                                   .op = op,
                                   .target =
                                       core::ManagementTarget{.kind = core::ManagementTarget::Kind::chat, .id = kGroup},
                                   .trigger_chat_id = 0,
                                   .idempotency_key = std::move(key),
                                   .confirmation_nonce = std::move(nonce)};
}

/* One basic group: the title is the command's own argument, and Telegram's id for the chat it makes is not known before
   the request. */
core::CreateBasicGroupCommand basic_command(std::string key, std::string title, std::vector<core::UserId> members,
                                            std::string nonce = {}) {
    return core::CreateBasicGroupCommand{.command =
                                             core::ManagementCommand{.trace_id = trace(),
                                                                     .actor = kHusband,
                                                                     .op = core::ManagementOp::create_basic_group_chat,
                                                                     .target = {},
                                                                     .trigger_chat_id = 0,
                                                                     .idempotency_key = std::move(key),
                                                                     .confirmation_nonce = std::move(nonce)},
                                         .title = std::move(title),
                                         .user_ids = std::move(members)};
}

/* One supergroup, or the channel it can be. */
core::CreateSupergroupCommand supergroup_command(std::string key, std::string title, bool is_channel,
                                                 std::string nonce = {}) {
    return core::CreateSupergroupCommand{.command =
                                             core::ManagementCommand{.trace_id = trace(),
                                                                     .actor = kHusband,
                                                                     .op = core::ManagementOp::create_supergroup_chat,
                                                                     .target = {},
                                                                     .trigger_chat_id = 0,
                                                                     .idempotency_key = std::move(key),
                                                                     .confirmation_nonce = std::move(nonce)},
                                         .title = std::move(title),
                                         .is_channel = is_channel};
}

/* A chat as TDLib describes it: the id, the title and what it is. */
td_api::object_ptr<td_api::chat> make_chat(core::ChatId id, std::string title, bool channel) {
    auto chat = td_api::make_object<td_api::chat>();
    chat->id_ = id;
    chat->title_ = std::move(title);
    chat->type_ = td_api::make_object<td_api::chatTypeSupergroup>(id, channel);
    return chat;
}

/* No line the channel wrote carries `text`: the redaction rule a chat's title is held to. */
bool no_line_carries(const LogCapture& logs, std::string_view text) {
    return std::ranges::none_of(logs.lines(), [text](const std::string& line) { return line.contains(text); });
}

} // namespace

/* The round trip: a join and a leave of one chat, neither of them confirmed — a membership is reversible — each one
   request, one row and one membership change. */
TEST_CASE("channel_tg: the bot joins and leaves a chat on an owner command",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto joining = f.management->join_chat(membership_command("cmd:join", core::ManagementOp::join_chat));
    REQUIRE(f.td->wait_for_function(td_api::joinChat::ID, kWait));
    REQUIRE(f.td->with_request<td_api::joinChat>(
        [](const td_api::joinChat& request) { return request.chat_id_ == kGroup; }));
    f.td->respond<td_api::joinChat>(td_api::make_object<td_api::chatJoinResultSuccess>(kGroup));
    const auto joined = joining.result();
    REQUIRE(joined.status == core::ManagementStatus::applied);
    REQUIRE(joined.code.empty());
    /* One row, the chat it acts on, and no nonce: a join is the owner's own reversible write. */
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::join_chat);
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(f.audit->rows.at(0).target.id == kGroup);
    REQUIRE(f.audit->rows.at(0).confirmation_id.empty());
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* The leave: a second later, because a chat's quota is one management call per second and the join spent it. */
    f.clock->advance(std::chrono::milliseconds{1000});
    auto leaving = f.management->leave_chat(membership_command("cmd:leave", core::ManagementOp::leave_chat));
    REQUIRE(f.td->wait_for_function(td_api::leaveChat::ID, kWait));
    REQUIRE(f.td->with_request<td_api::leaveChat>(
        [](const td_api::leaveChat& request) { return request.chat_id_ == kGroup; }));
    f.td->respond<td_api::leaveChat>(td_api::make_object<td_api::ok>());
    const auto left = leaving.result();
    REQUIRE(left.status == core::ManagementStatus::applied);
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::leave_chat);
    REQUIRE(f.audit->rows.at(1).confirmation_id.empty());

    /* Two changes, two applied operations — and both are the group family: the account's own counters stay untouched. */
    REQUIRE(f.telemetry->membership_changes() == 2);
    const auto ops = f.telemetry->management();
    REQUIRE(ops.size() == 2);
    REQUIRE(ops.at(0).first == core::ManagementOp::join_chat);
    REQUIRE(ops.at(0).second == core::ManagementStatus::applied);
    REQUIRE(ops.at(1).first == core::ManagementOp::leave_chat);
    REQUIRE(core::is_group_op(core::ManagementOp::join_chat));
    REQUIRE_FALSE(core::is_message_op(core::ManagementOp::leave_chat));

    /* The chat's own quota, whatever the method: the leave spent the first second's refill, so a third call to the same
       chat is refused before it reaches TDLib. */
    f.td->clear_sent();
    const auto throttled =
        f.management->join_chat(membership_command("cmd:again", core::ManagementOp::join_chat)).result();
    REQUIRE(throttled.status == core::ManagementStatus::refused);
    REQUIRE(throttled.code == "channel_rate_limit");
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "chat quota").empty());
}

/* A creation is destructive: the first call opens the nonce and sends nothing, the confirmed call makes the chat once,
   and a retry of that key answers from the row instead of making a second one. */
TEST_CASE("channel_tg: a group is created only on the confirmation and audited once",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    const std::string title = "Наши";
    const auto opening = f.management->create_basic_group_chat(basic_command("cmd:new", title, {kFriend})).result();
    REQUIRE(opening.status == core::ManagementStatus::refused);
    REQUIRE(opening.code == "confirmation_required");
    REQUIRE(opening.confirmation.has_value());
    REQUIRE(f.count_sent(td_api::createNewBasicGroupChat::ID) == 0);
    REQUIRE(f.audit->rows.empty());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    auto creating = f.management->create_basic_group_chat(basic_command("cmd:new", title, {kFriend}, nonce));
    REQUIRE(f.td->wait_for_function(td_api::createNewBasicGroupChat::ID, kWait));
    REQUIRE(
        f.td->with_request<td_api::createNewBasicGroupChat>([&title](const td_api::createNewBasicGroupChat& request) {
            return request.title_ == title && request.user_ids_.size() == 1 && request.user_ids_.front() == kFriend &&
                   request.message_auto_delete_time_ == 0;
        }));
    f.td->respond<td_api::createNewBasicGroupChat>(td_api::make_object<td_api::createdBasicGroupChat>(kGroup, nullptr));
    const auto created = creating.result();
    REQUIRE(created.status == core::ManagementStatus::applied);
    REQUIRE(f.audit->rows.size() == 1);
    const auto& row = f.audit->rows.at(0);
    REQUIRE(row.op == core::ManagementOp::create_basic_group_chat);
    /* The chat Telegram made, whose id is its own to assign: the row names the chat the account was about to make. */
    REQUIRE(row.target.kind == core::ManagementTarget::Kind::chat);
    REQUIRE(row.target.id == 0);
    REQUIRE(row.confirmation_id == nonce);
    REQUIRE(row.status == core::AuditStatus::applied);
    REQUIRE(f.telemetry->membership_changes() == 1);

    /* The retry carries no nonce and still answers, because the key is checked before one is touched: one group, one row. */
    const auto again = f.management->create_basic_group_chat(basic_command("cmd:new", title, {kFriend})).result();
    REQUIRE(again.status == core::ManagementStatus::applied);
    REQUIRE(f.count_sent(td_api::createNewBasicGroupChat::ID) == 1);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.telemetry->membership_changes() == 1);
    /* The title is the command's own argument: it is in the request and in no line the channel wrote. */
    REQUIRE(no_line_carries(logs, title));
}

/* A channel is a supergroup Telegram makes with the same one request, and the confirmation is the same second step. */
TEST_CASE("channel_tg: a channel is created on the confirmation", "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    const auto opening =
        f.management->create_supergroup_chat(supergroup_command("cmd:channel", "Погода", true)).result();
    REQUIRE(opening.status == core::ManagementStatus::refused);
    REQUIRE(opening.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    auto creating = f.management->create_supergroup_chat(supergroup_command("cmd:channel", "Погода", true, nonce));
    REQUIRE(f.td->wait_for_function(td_api::createNewSupergroupChat::ID, kWait));
    REQUIRE(f.td->with_request<td_api::createNewSupergroupChat>([](const td_api::createNewSupergroupChat& request) {
        /* A channel, not a forum, no description, no location, no import: only what the command says. */
        return request.title_ == "Погода" && request.is_channel_ && !request.is_forum_ && !request.for_import_ &&
               request.location_ == nullptr && request.description_.empty();
    }));
    f.td->respond<td_api::createNewSupergroupChat>(make_chat(kGroup, "Погода", true));
    const auto created = creating.result();
    REQUIRE(created.status == core::ManagementStatus::applied);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::create_supergroup_chat);
    REQUIRE(f.audit->rows.at(0).target.id == 0);
    REQUIRE(f.telemetry->membership_changes() == 1);
}

/* A title Telegram would refuse is audited as the failed operation it was, and nothing is sent: the value never leaves
   the process, and the nonce the owner already typed buys no request. */
TEST_CASE("channel_tg: an unusable title or roster is refused before the request and audited once",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    const auto opening = f.management->create_basic_group_chat(basic_command("cmd:empty", "", {})).result();
    REQUIRE(opening.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    const auto refused = f.management->create_basic_group_chat(basic_command("cmd:empty", "", {}, nonce)).result();
    REQUIRE(refused.status == core::ManagementStatus::failed);
    REQUIRE(refused.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::createNewBasicGroupChat::ID) == 0);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "invalid_operation");
    REQUIRE(f.telemetry->membership_changes() == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "field=title").empty());
}

/* The roster one creation may write is bounded: a command naming more members than the cap is refused before anything is
   built, and the refusal names the bound rather than the members. */
TEST_CASE("channel_tg: a creation past the roster bound is refused before the request",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    std::vector<core::UserId> too_many(core::kMaxGroupInvitees + 1, kFriend);
    const auto opening = f.management->create_basic_group_chat(basic_command("cmd:many", "Наши", too_many)).result();
    REQUIRE(opening.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    const auto refused =
        f.management->create_basic_group_chat(basic_command("cmd:many", "Наши", std::move(too_many), nonce)).result();
    REQUIRE(refused.status == core::ManagementStatus::failed);
    REQUIRE(refused.code == "invalid_operation");
    REQUIRE(f.count_sent(td_api::createNewBasicGroupChat::ID) == 0);
    /* The nonce the owner typed bought no request, and the operation is the failure the row records. */
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "invalid_operation");
    REQUIRE(f.telemetry->membership_changes() == 0);
}

/* A public search answers titles and metadata, at most channel::kMaxSearchedChats of them even when Telegram names more,
   and it changes nothing: no row, no counter, no confirmation. */
TEST_CASE("channel_tg: a public search answers bounded titles and nothing else",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    auto searching = f.management->search_public_chats(trace(), "погода");
    REQUIRE(f.td->wait_for_function(td_api::searchPublicChats::ID, kWait));
    REQUIRE(f.td->with_request<td_api::searchPublicChats>([](const td_api::searchPublicChats& request) {
        /* TDLib's own directory, with no type filter: a supergroup and a channel are both what the owner may join. */
        return request.query_ == "погода" && request.type_filter_ == nullptr;
    }));
    /* More ids than one answer may carry: the extra ones are never named. */
    td_api::array<td_api::int53> ids;
    for (std::int64_t i = 0; i < static_cast<std::int64_t>(core::channel::kMaxSearchedChats) + 5; ++i)
        ids.push_back(kGroup + i);
    f.td->respond<td_api::searchPublicChats>(
        td_api::make_object<td_api::chats>(static_cast<std::int32_t>(ids.size()), std::move(ids)));
    /* Each id is named by one getChat, and the search stops at the bound. */
    for (std::size_t i = 0; i < core::channel::kMaxSearchedChats; ++i) {
        REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait, i + 1));
        f.td->respond<td_api::getChat>(
            make_chat(kGroup + static_cast<core::ChatId>(i), "public-" + std::to_string(i), i % 2 == 0));
    }

    const auto found = searching.result();
    REQUIRE(found.has_value());
    REQUIRE(found->size() == core::channel::kMaxSearchedChats);
    REQUIRE(found->at(0).chat_id == kGroup);
    REQUIRE(found->at(0).title == "public-0");
    REQUIRE(found->at(0).kind == core::channel::ChatKind::channel);
    REQUIRE(found->at(1).kind == core::channel::ChatKind::group);
    REQUIRE(f.count_sent(td_api::getChat::ID) == core::channel::kMaxSearchedChats);
    /* A read changes nothing: no audit row, no counter, no confirmation. */
    REQUIRE(f.audit->rows.empty());
    REQUIRE(f.telemetry->management().empty());
    REQUIRE(f.telemetry->membership_changes() == 0);
}

/* A 429 pauses the whole account whatever it answered: the join is the one failed operation, and a membership call of
   another method waits for the delay the server stated instead of reaching TDLib. */
TEST_CASE("channel_tg: a membership call honours the flood wait and is not retried before it",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto joining = f.management->join_chat(membership_command("cmd:join", core::ManagementOp::join_chat));
    REQUIRE(f.td->wait_for_function(td_api::joinChat::ID, kWait));
    f.td->respond<td_api::joinChat>(td_api::make_object<td_api::error>(429, "Too Many Requests: retry after 5"));
    const auto failed = joining.result();
    REQUIRE(failed.status == core::ManagementStatus::failed);
    REQUIRE(failed.code == "channel_rate_limit");
    /* The pause was taken, counted once, and recorded as the failure the operation was. */
    REQUIRE(f.telemetry->flood_wait_count() == 1);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "channel_rate_limit");
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "flood-wait on joinChat").empty());

    /* Another method entirely is paused too: the delay is the account's, and nothing reaches TDLib. */
    const auto paused =
        f.management->leave_chat(membership_command("cmd:leave", core::ManagementOp::leave_chat)).result();
    REQUIRE(paused.status == core::ManagementStatus::refused);
    REQUIRE(paused.code == "channel_rate_limit");
    REQUIRE(f.count_sent(td_api::leaveChat::ID) == 0);
    REQUIRE(f.audit->rows.size() == 1);

    /* Once the delay has passed, the same call goes through: the pause is a wait and not a refusal for good. */
    f.clock->advance(std::chrono::milliseconds{6000});
    auto leaving = f.management->leave_chat(membership_command("cmd:leave", core::ManagementOp::leave_chat));
    REQUIRE(f.td->wait_for_function(td_api::leaveChat::ID, kWait));
    f.td->respond<td_api::leaveChat>(td_api::make_object<td_api::ok>());
    REQUIRE(leaving.result().status == core::ManagementStatus::applied);
    REQUIRE(f.telemetry->membership_changes() == 1);
}

/* A join the chat's administration refuses is the operation failed on permission, not a membership: the row carries the
   code, no change is counted, and an answer of a shape TDLib never promises is the request's own failure. */
TEST_CASE("channel_tg: a join Telegram declines is a failed operation, not a membership",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    auto joining = f.management->join_chat(membership_command("cmd:declined", core::ManagementOp::join_chat));
    REQUIRE(f.td->wait_for_function(td_api::joinChat::ID, kWait));
    f.td->respond<td_api::joinChat>(td_api::make_object<td_api::chatJoinResultDeclined>());
    const auto declined = joining.result();
    REQUIRE(declined.status == core::ManagementStatus::failed);
    REQUIRE(declined.code == "permission_denied");
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).code == "permission_denied");
    REQUIRE(f.telemetry->membership_changes() == 0);

    /* A guard bot whose approval is still owed is the same refusal: the account is not in the chat yet. */
    f.clock->advance(std::chrono::milliseconds{1000});
    auto guarded = f.management->join_chat(membership_command("cmd:guarded", core::ManagementOp::join_chat));
    REQUIRE(f.td->wait_for_function(td_api::joinChat::ID, kWait, 2));
    f.td->respond<td_api::joinChat>(td_api::make_object<td_api::chatJoinResultGuardBotApprovalRequired>(kFriend, 1));
    REQUIRE(guarded.result().code == "permission_denied");
    REQUIRE(f.telemetry->membership_changes() == 0);
}

/* A pending join request is the operation applied: the owner asked, Telegram took the ask, and whether the chat's
   moderators say yes is theirs to decide. */
TEST_CASE("channel_tg: a join request waiting for a moderator is an applied operation",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    auto joining = f.management->join_chat(membership_command("cmd:request", core::ManagementOp::join_chat));
    REQUIRE(f.td->wait_for_function(td_api::joinChat::ID, kWait));
    f.td->respond<td_api::joinChat>(td_api::make_object<td_api::chatJoinResultRequestSent>());
    const auto requested = joining.result();
    REQUIRE(requested.status == core::ManagementStatus::applied);
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);
    REQUIRE(f.telemetry->membership_changes() == 1);
}
