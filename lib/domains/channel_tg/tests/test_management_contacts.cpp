/** @file test_management_contacts.cpp The contact half of the owner-command path: the contact round trips and an import,
    the contact list rebuilt, the account's block list, and the refusals — a missing confirmation, a flood wait, a
    deadline and a retried key — over the real receive loop and the fake TDLib */

/* RULE-ACCESS-08's operations, over the session's own path: every case starts a coroutine of the channel's management
   half, scripts what TDLib answers, and reads what the caller and the audit store got. What the cases pin is the
   operation, not the plumbing: the one TDLib request an operation is, the audit row it leaves, and the fact that a
   refused or replayed call sends nothing. */

#include "fixtures/fixture.hpp"

#include "core/channel/management.hpp"
#include "queries/pending_queries.hpp"

#include <catch2/catch_test_macros.hpp>

#include <spdlog/common.h>
#include <td/telegram/td_api.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace channel_tg = aw::smlq_sfw::channel_tg;
namespace td_api = td::td_api;

namespace {

using channel_tg_test::Fixture;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;

/* The contact every case acts on, and the record an add files for them. */
constexpr std::int64_t kContact = 555;

/* The trace every case drives its operation under: a fresh string per use, so nothing is initialised at static time. */
core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

core::ManagementCommand command(core::ManagementOp op, std::string key, std::string nonce = {},
                                std::int64_t user_id = kContact) {
    return core::ManagementCommand{
        .trace_id = trace(),
        .actor = channel_tg_test::kHusband,
        .op = op,
        .target = core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = user_id},
        .idempotency_key = std::move(key),
        .confirmation_nonce = std::move(nonce)};
}

core::AddContactCommand add_command(std::string key) {
    return core::AddContactCommand{
        .command = command(core::ManagementOp::add_contact, std::move(key)),
        .contact = core::ContactDraft{.phone_number = "+15550100", .first_name = "Ann", .last_name = "Lee"}};
}

/* The users answer a getContacts or a getUser request is scripted with. */
td_api::object_ptr<td_api::users> make_users(const std::vector<std::int64_t>& ids) {
    td_api::array<td_api::int53> user_ids;
    user_ids.reserve(ids.size());
    for (const auto id : ids)
        user_ids.push_back(id);
    return td_api::make_object<td_api::users>(static_cast<std::int32_t>(ids.size()), std::move(user_ids));
}

/* A user as getUser answers: the names, the active username and the number the account holds — which the answer
   reports as a fact and never as its digits. */
td_api::object_ptr<td_api::user> make_user(std::int64_t id, std::string first_name, std::string last_name,
                                           std::vector<std::string> usernames = {"ann_lee"}) {
    auto user = td_api::make_object<td_api::user>();
    user->id_ = id;
    user->first_name_ = std::move(first_name);
    user->last_name_ = std::move(last_name);
    user->usernames_ = td_api::make_object<td_api::usernames>(std::move(usernames), td_api::array<std::string>{}, "",
                                                              td_api::array<std::string>{}, "");
    user->phone_number_ = "+15550100";
    return user;
}

} // namespace

/* The two contact round trips: an add is the owner command alone and one addContact, a remove is confirmed first and
   then one removeContacts — each one audit row, and a removal without its nonce sends nothing at all. */
TEST_CASE("channel_tg: an owner command adds a contact and a confirmed one removes it",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    auto adding = f.management->add_contact(add_command("cmd:add"));
    REQUIRE(f.td->wait_for_function(td_api::addContact::ID, kWait));
    f.td->respond<td_api::addContact>(td_api::make_object<td_api::ok>());
    const auto added = adding.result();

    REQUIRE(added.status == core::ManagementStatus::applied);
    REQUIRE(added.code.empty());
    /* What Telegram was asked is the one request of the operation: the user, their record, and the owner's own number
       never shared with them. */
    REQUIRE(f.td->with_request<td_api::addContact>([](const td_api::addContact& request) {
        return request.user_id_ == kContact && request.contact_ != nullptr &&
               request.contact_->phone_number_ == "+15550100" && request.contact_->first_name_ == "Ann" &&
               !request.share_phone_number_;
    }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::add_contact);
    REQUIRE(f.audit->rows.at(0).target.kind == core::ManagementTarget::Kind::user);
    REQUIRE(f.audit->rows.at(0).target.id == kContact);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* The removal is destructive: the first call opens the confirmation, claims nothing and sends nothing. */
    auto opened = f.management->delete_contacts(command(core::ManagementOp::delete_contacts, "cmd:remove"));
    const auto opening = opened.result();
    REQUIRE(opening.status == core::ManagementStatus::refused);
    REQUIRE(opening.code == "confirmation_required");
    REQUIRE(opening.confirmation.has_value());
    REQUIRE(f.count_sent(td_api::removeContacts::ID) == 0);
    REQUIRE(f.audit->rows.size() == 1);
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opening.confirmation->nonce;

    /* The nonce that call answered with runs it, once, for the one id the command names. */
    auto removing = f.management->delete_contacts(command(core::ManagementOp::delete_contacts, "cmd:remove", nonce));
    REQUIRE(f.td->wait_for_function(td_api::removeContacts::ID, kWait));
    f.td->respond<td_api::removeContacts>(td_api::make_object<td_api::ok>());
    const auto removed = removing.result();
    REQUIRE(removed.status == core::ManagementStatus::applied);
    REQUIRE(f.td->with_request<td_api::removeContacts>([](const td_api::removeContacts& request) {
        return request.user_ids_.size() == 1 && request.user_ids_.front() == kContact;
    }));
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::delete_contacts);
    REQUIRE(f.audit->rows.at(1).confirmation_id == nonce);
    REQUIRE(f.audit->rows.at(1).status == core::AuditStatus::applied);
    /* The whole round trip moved the family's counters once per operation, and no more. */
    REQUIRE(f.telemetry->management().size() == 3);
    REQUIRE(f.telemetry->management().at(1).second == core::ManagementStatus::refused);
    REQUIRE(f.telemetry->management().at(2).second == core::ManagementStatus::applied);
}

/* getContacts answers ids only, so the rebuild costs one getUser per id — in Telegram's order, cut to the contract's
   bound, and rebuilt from this answer alone. */
TEST_CASE("channel_tg: the contact list is rebuilt from Telegram's answer, at most kMaxContacts",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    /* One id more than the bound: the answer carries the bound and the walk stops there. */
    std::vector<std::int64_t> ids;
    ids.reserve(core::kMaxContacts + 1);
    for (std::size_t i = 0; i <= core::kMaxContacts; ++i)
        ids.push_back(601 + static_cast<std::int64_t>(i));

    auto listed = f.management->get_contacts(trace());
    REQUIRE(f.td->wait_for_function(td_api::getContacts::ID, kWait));
    f.td->respond<td_api::getContacts>(make_users(ids));
    for (std::size_t i = 0; i < core::kMaxContacts; ++i) {
        REQUIRE(f.td->wait_for_function(td_api::getUser::ID, kWait, i + 1));
        f.td->respond<td_api::getUser>(make_user(ids.at(i), "Ann", ""));
    }

    const auto answer = listed.result();
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == core::kMaxContacts);
    REQUIRE(answer->at(0).user_id == ids.at(0));
    REQUIRE(answer->at(0).first_name == "Ann");
    REQUIRE(answer->at(0).username == "ann_lee");
    /* The account holds a number for the contact; the answer says so and carries none of it. */
    REQUIRE(answer->at(0).has_phone_number);
    REQUIRE(f.count_sent(td_api::getUser::ID) == core::kMaxContacts);
    /* A read claims no row and moves no management counter: nothing changed. */
    REQUIRE(f.audit->rows.empty());
    REQUIRE(f.telemetry->management().empty());
}

/* The block list is the account's own API, never a list this build keeps: the same request with TDLib's main list
   blocks, and with none unblocks. Both are privileged, so both are confirmed. */
TEST_CASE("channel_tg: the block list is Telegram's, and an unblock is the same request with none",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    auto opening = f.management->block(command(core::ManagementOp::block, "cmd:block"));
    const auto asked = opening.result();
    REQUIRE(asked.code == "confirmation_required");
    REQUIRE(f.count_sent(td_api::setMessageSenderBlockList::ID) == 0);
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto blocking = asked.confirmation->nonce;

    auto blocking_call = f.management->block(command(core::ManagementOp::block, "cmd:block", blocking));
    REQUIRE(f.td->wait_for_function(td_api::setMessageSenderBlockList::ID, kWait));
    f.td->respond<td_api::setMessageSenderBlockList>(td_api::make_object<td_api::ok>());
    REQUIRE(blocking_call.result().status == core::ManagementStatus::applied);
    REQUIRE(f.td->with_request<td_api::setMessageSenderBlockList>([](const td_api::setMessageSenderBlockList& request) {
        if (request.sender_id_ == nullptr || request.sender_id_->get_id() != td_api::messageSenderUser::ID) {
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was checked
        const auto& sender = static_cast<const td_api::messageSenderUser&>(*request.sender_id_);
        return sender.user_id_ == kContact && request.block_list_ != nullptr &&
               request.block_list_->get_id() == td_api::blockListMain::ID;
    }));

    auto opening_unblock = f.management->unblock(command(core::ManagementOp::unblock, "cmd:unblock"));
    const auto asked_unblock = opening_unblock.result();
    REQUIRE(asked_unblock.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto unblocking = asked_unblock.confirmation->nonce;
    auto unblocking_call = f.management->unblock(command(core::ManagementOp::unblock, "cmd:unblock", unblocking));
    REQUIRE(f.td->wait_for_function(td_api::setMessageSenderBlockList::ID, kWait, 2));
    f.td->respond<td_api::setMessageSenderBlockList>(td_api::make_object<td_api::ok>());
    REQUIRE(unblocking_call.result().status == core::ManagementStatus::applied);
    REQUIRE(f.td->count_where<td_api::setMessageSenderBlockList>(
                [](const td_api::setMessageSenderBlockList& request) { return request.block_list_ == nullptr; }) == 1);

    /* Two operations, two rows, and the second one names the confirmation that ran it. */
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::block);
    REQUIRE(f.audit->rows.at(1).op == core::ManagementOp::unblock);
    REQUIRE(f.audit->rows.at(1).confirmation_id == unblocking);
}

/* A 429 is the account's rate limit, not the operation's own failure: the answer names it, the pause is the channel's,
   and the next command of any method is refused before it is claimed or sent. */
TEST_CASE("channel_tg: a flood wait pauses the account and no operation is retried before it",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto attempting = f.management->add_contact(add_command("cmd:flood"));
    REQUIRE(f.td->wait_for_function(td_api::addContact::ID, kWait));
    f.td->respond<td_api::addContact>(td_api::make_object<td_api::error>(429, "Too Many Requests: retry after 7"));
    const auto refused = attempting.result();

    REQUIRE(refused.status == core::ManagementStatus::failed);
    REQUIRE(refused.code == "channel_rate_limit");
    /* The pause was honoured and counted once, and the operation is recorded as the failure it was. */
    REQUIRE(f.telemetry->flood_wait_count() == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "flood-wait on addContact").empty());
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "channel_rate_limit");

    /* The next command does not reach TDLib at all: no retry before the delay Telegram stated. */
    f.td->clear_sent();
    auto retrying = f.management->add_contact(add_command("cmd:flood-2"));
    const auto throttled = retrying.result();
    REQUIRE(throttled.status == core::ManagementStatus::refused);
    REQUIRE(throttled.code == "channel_rate_limit");
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "flood-wait cooldown").empty());
}

/* The key is checked before anything is claimed: a retry answers from the row its first call left, sends nothing and
   moves no counter — the destructive call cannot happen twice. */
TEST_CASE("channel_tg: a retried key answers from the audit row and sends nothing",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Fixture f;

    auto adding = f.management->add_contact(add_command("cmd:once"));
    REQUIRE(f.td->wait_for_function(td_api::addContact::ID, kWait));
    f.td->respond<td_api::addContact>(td_api::make_object<td_api::ok>());
    REQUIRE(adding.result().status == core::ManagementStatus::applied);
    f.td->clear_sent();

    auto retrying = f.management->add_contact(add_command("cmd:once"));
    const auto replayed = retrying.result();
    REQUIRE(replayed.status == core::ManagementStatus::applied);
    REQUIRE(replayed.code.empty());
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.audit->rows.size() == 1);
    /* One operation ran, so one counter moved: the replay answers without being an operation. */
    REQUIRE(f.telemetry->management().size() == 1);
    REQUIRE(f.telemetry->management_latency() == 1);
}

/* Each management method has its own budget: the two calls of a confirmed operation pass, and a burst of one method is
   refused without spending another's tokens. */
TEST_CASE("channel_tg: each management method has its own budget", "[channel_tg][management][RULE-ACCESS-08]") {
    LogCapture logs;
    Fixture f;

    /* add_contact's burst is two; its third call in the window is refused by the limiter and sends nothing. */
    for (int i = 0; i < 2; ++i) {
        auto adding = f.management->add_contact(add_command("cmd:budget-" + std::to_string(i)));
        REQUIRE(f.td->wait_for_function(td_api::addContact::ID, kWait, static_cast<std::size_t>(i + 1)));
        f.td->respond<td_api::addContact>(td_api::make_object<td_api::ok>());
        REQUIRE(adding.result().status == core::ManagementStatus::applied);
    }
    f.td->clear_sent();
    auto third = f.management->add_contact(add_command("cmd:budget-2"));
    const auto refused = third.result();
    REQUIRE(refused.status == core::ManagementStatus::refused);
    REQUIRE(refused.code == "channel_rate_limit");
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "management quota").empty());

    /* A method nobody has spent still has its tokens: a block opens its confirmation. */
    auto opening = f.management->block(command(core::ManagementOp::block, "cmd:budget-block"));
    REQUIRE(opening.result().code == "confirmation_required");
}

/* An import is the one write that names no user before Telegram resolves the list: its target is the list itself, id 0,
   and what it writes is the phone numbers and names of the command — never recorded anywhere. */
TEST_CASE("channel_tg: an import writes a whole list and its target is the list itself",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    const auto command_with_list = [&] {
        return core::ImportContactsCommand{
            .command =
                core::ManagementCommand{.trace_id = trace(),
                                        .actor = channel_tg_test::kHusband,
                                        .op = core::ManagementOp::import_contacts,
                                        .target =
                                            core::ManagementTarget{.kind = core::ManagementTarget::Kind::user, .id = 0},
                                        .idempotency_key = "cmd:import",
                                        .confirmation_nonce = {}},
            .contacts = {core::ContactDraft{.phone_number = "+15550101", .first_name = "Ann", .last_name = "Lee"},
                         core::ContactDraft{.phone_number = "+15550102", .first_name = "Bob", .last_name = ""}}};
    };

    auto opening = f.management->import_contacts(command_with_list());
    const auto asked = opening.result();
    REQUIRE(asked.status == core::ManagementStatus::refused);
    REQUIRE(asked.code == "confirmation_required");
    REQUIRE(f.count_sent(td_api::importContacts::ID) == 0);
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = asked.confirmation->nonce;

    auto importing = command_with_list();
    importing.command.confirmation_nonce = nonce;
    auto call = f.management->import_contacts(std::move(importing));
    REQUIRE(f.td->wait_for_function(td_api::importContacts::ID, kWait));
    td_api::array<td_api::int53> imported_ids;
    imported_ids.push_back(701);
    imported_ids.push_back(702);
    td_api::array<td_api::int32> importers;
    importers.push_back(1);
    importers.push_back(1);
    f.td->respond<td_api::importContacts>(
        td_api::make_object<td_api::importedContacts>(std::move(imported_ids), std::move(importers)));
    REQUIRE(call.result().status == core::ManagementStatus::applied);

    /* One request, the command's two records in it — and an audit row that names the operation and no resolved id. */
    REQUIRE(f.td->with_request<td_api::importContacts>([](const td_api::importContacts& request) {
        return request.contacts_.size() == 2 && request.contacts_.at(0)->phone_number_ == "+15550101" &&
               request.contacts_.at(1)->last_name_.empty();
    }));
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).op == core::ManagementOp::import_contacts);
    REQUIRE(f.audit->rows.at(0).target.id == 0);
    REQUIRE(f.audit->rows.at(0).confirmation_id == nonce);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::applied);

    /* A list past the bound is the operation's own refusal, audited as the failed import it was: one nonce later, and
       nothing of it reaches Telegram. Another command after the pair waits for the method's budget to refill. */
    f.clock->advance(std::chrono::seconds{30});
    f.td->clear_sent();
    auto oversized = command_with_list();
    oversized.command.idempotency_key = "cmd:import-big";
    oversized.contacts.resize(core::kMaxContacts + 1);
    auto big_opening = f.management->import_contacts(oversized);
    const auto big_asked = big_opening.result();
    REQUIRE(big_asked.code == "confirmation_required");
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    oversized.command.confirmation_nonce = big_asked.confirmation->nonce;
    auto refused = f.management->import_contacts(std::move(oversized));
    const auto big_answer = refused.result();
    REQUIRE(big_answer.status == core::ManagementStatus::failed);
    REQUIRE(big_answer.code == "invalid_operation");
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.audit->rows.size() == 2);
    REQUIRE(f.audit->rows.at(1).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(1).code == "invalid_operation");

    /* Redaction: the number the command carried is in the request and in no line the channel wrote — not in the gate's
       confirmation line, not in the audit line, not in a failure's. The row cannot hold it: no column exists. */
    REQUIRE(std::ranges::none_of(logs.lines(), [](const std::string& line) { return line.contains("+15550101"); }));
}

/* A TDLib that never answers does not leave the operation suspended or its claim pending: the slot expires on the
   injected clock, the operation is answered and audited failed with its own code, and a retry answers from that row. */
TEST_CASE("channel_tg: an operation whose answer never comes is failed at the deadline",
          "[channel_tg][management][RULE-ACCESS-08][log]") {
    LogCapture logs;
    Fixture f;

    auto adding = f.management->add_contact(add_command("cmd:silent"));
    REQUIRE(f.td->wait_for_function(td_api::addContact::ID, kWait));
    f.clock->advance(channel_tg::kAnswerTimeout + std::chrono::milliseconds{1});
    /* The gate's one line for a failed operation names the code the operation did not run under; the deadline itself is
       the slot table's, and its wording never reaches the log because the operation answers for it. */
    REQUIRE(logs.wait_for_line(spdlog::level::level_enum::warn, "management failed"));

    const auto answer = adding.result();
    REQUIRE(answer.status == core::ManagementStatus::failed);
    /* Nothing ran, as far as this build can know: the row says failed rather than staying `pending`, so a retry
       answers from it and never repeats the call. */
    REQUIRE(answer.code == "channel_send_fail");
    REQUIRE(f.audit->rows.size() == 1);
    REQUIRE(f.audit->rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(f.audit->rows.at(0).code == "channel_send_fail");
}
