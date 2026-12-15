/** @file test_management.cpp The one management command path: the owner check, the second confirmation, the idempotency
    key and the audit row, over the fakes and the fake client */

#include "management_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <spdlog/spdlog.h>
#include <td/telegram/td_api.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace tg = aw::smlq_sfw::channel_tg;
namespace testing = aw::smlq_sfw::channel_tg::testing;
using aw::smlq_sfw::channel_tg::management_test::at;
using aw::smlq_sfw::channel_tg::management_test::command;
using aw::smlq_sfw::channel_tg::management_test::contact;
using aw::smlq_sfw::channel_tg::management_test::failing;
using aw::smlq_sfw::channel_tg::management_test::Harness;
using aw::smlq_sfw::channel_tg::management_test::kOtherChat;
using aw::smlq_sfw::channel_tg::management_test::kOwner;
using aw::smlq_sfw::channel_tg::management_test::kStart;
using aw::smlq_sfw::channel_tg::management_test::kStranger;
using aw::smlq_sfw::channel_tg::management_test::message_command;
using aw::smlq_sfw::channel_tg::management_test::trace;

/* RULE-ACCESS-08's owner command: anybody but the owner is refused before a store call, an audit row or a request. */
TEST_CASE("channel_tg: a management call from anybody but the owner is denied before anything is stored or sent",
          "[channel_tg][management][RULE-ACCESS-08]") {
    testing::LogCapture log;
    Harness harness;
    auto call = command("cmd:1");
    call.actor = kStranger;

    const auto answer = harness.gate().run(call, harness.remove_contact()).result();

    REQUIRE(answer.status == core::ManagementStatus::denied);
    REQUIRE(answer.code == "permission_denied");
    REQUIRE_FALSE(answer.confirmation.has_value());
    REQUIRE(harness.store().rows.empty());
    REQUIRE(harness.store().confirmations.empty());
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.client().sent_function_ids().empty());
    REQUIRE(harness.telemetry().permission_denied_count() == 1);
    const auto events = harness.telemetry().management();
    REQUIRE(events.size() == 1);
    REQUIRE(events.at(0).first == core::ManagementOp::delete_contacts);
    REQUIRE(events.at(0).second == core::ManagementStatus::denied);
    const auto line = log.line_containing(spdlog::level::warn, "management denied");
    REQUIRE_FALSE(line.empty());
    REQUIRE(line.contains("trace_id=0000000000000001"));
}

/* The first call of a destructive operation is the request for its second step: one nonce, five minutes, nothing run. */
TEST_CASE("channel_tg: a destructive operation without a nonce opens one confirmation and runs nothing",
          "[channel_tg][management][RULE-ACCESS-08]") {
    testing::LogCapture log;
    Harness harness;

    const auto answer = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();

    REQUIRE(answer.status == core::ManagementStatus::refused);
    REQUIRE(answer.code == "confirmation_required");
    REQUIRE(answer.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto& issued = answer.confirmation.value();
    REQUIRE(core::is_trace_id(issued.nonce));
    /* docs/MEMORY.md § The management audit states the five-minute expiry; the constant and the sentence move together. */
    REQUIRE(core::kConfirmationTtl == std::chrono::seconds{300});
    REQUIRE(issued.expires_at == at(kStart) + core::kConfirmationTtl);
    REQUIRE(harness.store().rows.empty());
    REQUIRE(harness.store().confirmations.size() == 1);
    REQUIRE(harness.store().confirmations.at(0).nonce == issued.nonce);
    REQUIRE(harness.store().confirmations.at(0).op == core::ManagementOp::delete_contacts);
    REQUIRE(harness.store().confirmations.at(0).target.id == contact().id);
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.client().sent_function_ids().empty());
    const auto events = harness.telemetry().management();
    REQUIRE(events.size() == 1);
    REQUIRE(events.at(0).second == core::ManagementStatus::refused);
    REQUIRE(log.line_containing(spdlog::level::debug, "management confirmation opened").empty());
    REQUIRE_FALSE(log.line_containing(spdlog::level::info, "management confirmation opened").empty());
}

/* A nonce is open once and only inside its five minutes: expired, already consumed and never issued are the same
   refusal, and none of them runs the operation. */
TEST_CASE("channel_tg: an expired, consumed, unknown or foreign nonce is refused before the operation runs",
          "[channel_tg][management][RULE-ACCESS-08]") {
    testing::LogCapture log;
    Harness harness;

    const auto opened = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();
    REQUIRE(opened.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opened.confirmation->nonce;

    /* The expiry instant itself is closed: the nonce lives through the 300 s before it and not through that second. */
    harness.advance(300);
    const auto expired = harness.gate().run(command("cmd:1", nonce), harness.remove_contact()).result();
    REQUIRE(expired.status == core::ManagementStatus::refused);
    REQUIRE(expired.code == "confirmation_expired");
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.store().rows.empty());
    REQUIRE(harness.client().sent_function_ids().empty());

    /* One nonce, one operation: consumed by the confirmed call, refused for the next key. */
    harness.advance(-300);
    const auto fresh = harness.gate().run(command("cmd:2"), harness.remove_contact()).result();
    REQUIRE(fresh.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto second = fresh.confirmation->nonce;
    const auto applied = harness.gate().run(command("cmd:2", second), harness.remove_contact()).result();
    REQUIRE(applied.status == core::ManagementStatus::applied);
    REQUIRE(harness.runs() == 1);
    const auto reused = harness.gate().run(command("cmd:3", second), harness.remove_contact()).result();
    REQUIRE(reused.status == core::ManagementStatus::refused);
    REQUIRE(reused.code == "confirmation_expired");
    REQUIRE(harness.runs() == 1);

    /* A nonce opened for one step does not confirm another: the same nonce with another target is refused, and the
       nonce it was opened for still works afterwards. */
    const auto elsewhere = harness.gate().run(command("cmd:5"), harness.remove_contact()).result();
    REQUIRE(elsewhere.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto other_nonce = elsewhere.confirmation->nonce;
    auto other_target = command("cmd:6", other_nonce);
    other_target.target.id = contact().id + 1;
    const auto foreign = harness.gate().run(other_target, harness.remove_contact()).result();
    REQUIRE(foreign.status == core::ManagementStatus::refused);
    REQUIRE(foreign.code == "confirmation_expired");
    REQUIRE(harness.runs() == 1);
    const auto own = harness.gate().run(command("cmd:5", other_nonce), harness.remove_contact()).result();
    REQUIRE(own.status == core::ManagementStatus::applied);
    REQUIRE(harness.runs() == 2);

    /* A nonce this build never issued is refused the same way, before the row is claimed. */
    const auto unknown = harness.gate().run(command("cmd:4", "ffffffffffffffff"), harness.remove_contact()).result();
    REQUIRE(unknown.status == core::ManagementStatus::refused);
    REQUIRE(unknown.code == "confirmation_expired");
    REQUIRE(harness.store().rows.size() == 2);
    REQUIRE_FALSE(log.line_containing(spdlog::level::warn, "confirmation is expired").empty());
}

/* A confirmed operation runs once, leaves one row, and its retry answers from that row: the destructive call cannot
   happen twice. */
TEST_CASE("channel_tg: a confirmed operation runs once, is audited once, and a retry answers from the record",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;

    const auto opened = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();
    REQUIRE(opened.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opened.confirmation->nonce;

    const auto applied = harness.gate().run(command("cmd:1", nonce), harness.remove_contact()).result();
    REQUIRE(applied.status == core::ManagementStatus::applied);
    REQUIRE(applied.code.empty());
    REQUIRE(harness.runs() == 1);
    REQUIRE(harness.client().sent_function_ids() == std::vector<td::td_api::int32>{td::td_api::removeContacts::ID});
    REQUIRE(harness.store().rows.size() == 1);
    const auto& row = harness.store().rows.at(0);
    REQUIRE(row.status == core::AuditStatus::applied);
    REQUIRE(row.trace_id == trace());
    REQUIRE(row.actor == kOwner);
    REQUIRE(row.op == core::ManagementOp::delete_contacts);
    REQUIRE(row.target.kind == core::ManagementTarget::Kind::user);
    REQUIRE(row.target.id == contact().id);
    REQUIRE(row.confirmation_id == nonce);
    REQUIRE(row.idempotency_key == "cmd:1");
    /* One operation, one audit row, one request: the confirmed call is the only time the operation ran. */
    REQUIRE(harness.telemetry().management().size() == 2);
    REQUIRE(harness.telemetry().management().at(0).second == core::ManagementStatus::refused);
    REQUIRE(harness.telemetry().management().at(1).second == core::ManagementStatus::applied);
    REQUIRE(harness.telemetry().management_latency() == 1);

    /* The retry carries no nonce and still answers, because the key is checked before one is touched. */
    const auto replayed = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();
    REQUIRE(replayed.status == core::ManagementStatus::applied);
    REQUIRE(harness.runs() == 1);
    REQUIRE(harness.store().rows.size() == 1);
    REQUIRE(harness.telemetry().management().size() == 2);
}

/* A claim whose process did not finish is the unknown outcome the claim exists for: it is refused, never repeated. */
TEST_CASE("channel_tg: a retry of an unfinished claim is refused, not repeated",
          "[channel_tg][management][RULE-ACCESS-08]") {
    testing::LogCapture log;
    Harness harness;
    harness.store().rows.push_back(core::AuditRecord{.trace_id = trace(),
                                                     .actor = kOwner,
                                                     .op = core::ManagementOp::delete_contacts,
                                                     .target = contact(),
                                                     .idempotency_key = "cmd:1",
                                                     .confirmation_id = "aaaaaaaaaaaaaaa1",
                                                     .status = core::AuditStatus::pending,
                                                     .code = {},
                                                     .at = at(kStart)});

    const auto answer = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();

    REQUIRE(answer.status == core::ManagementStatus::failed);
    REQUIRE(answer.code == "invalid_operation");
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.client().sent_function_ids().empty());
    REQUIRE_FALSE(log.line_containing(spdlog::level::warn, "unfinished claim").empty());
}

/* A failed operation writes its code into the claimed row, and a store that cannot write the audit never lets a
   destructive operation look successful (RULE-ACCESS-08). */
TEST_CASE("channel_tg: a failed operation is audited, and a store failure answers failed",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;

    /* The confirmed call's operation fails: one row, failed, its code. */
    const auto opened = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();
    REQUIRE(opened.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    const auto nonce = opened.confirmation->nonce;
    const auto failed = harness.gate().run(command("cmd:1", nonce), failing()).result();
    REQUIRE(failed.status == core::ManagementStatus::failed);
    REQUIRE(failed.code == "channel_send_fail");
    REQUIRE(harness.store().rows.size() == 1);
    REQUIRE(harness.store().rows.at(0).status == core::AuditStatus::failed);
    REQUIRE(harness.store().rows.at(0).code == "channel_send_fail");

    /* The store fails at the claim: the operation does not run at all. */
    Harness broken;
    broken.store().fail = testing::FakeAuditStore::Step::claim;
    const auto unclaimed =
        broken.gate().run(command("cmd:1", "", core::ManagementOp::add_contact), broken.remove_contact()).result();
    REQUIRE(unclaimed.status == core::ManagementStatus::failed);
    REQUIRE(unclaimed.code == "management_store_failed");
    REQUIRE(broken.runs() == 0);
    REQUIRE(broken.client().sent_function_ids().empty());

    /* The store fails at the finish: the operation ran and is still answered failed, with the row left as claimed. */
    Harness half;
    half.store().fail = testing::FakeAuditStore::Step::finish;
    const auto unrecorded =
        half.gate().run(command("cmd:1", "", core::ManagementOp::add_contact), half.remove_contact()).result();
    REQUIRE(unrecorded.status == core::ManagementStatus::failed);
    REQUIRE(unrecorded.code == "management_store_failed");
    REQUIRE(half.runs() == 1);
    REQUIRE(half.store().rows.size() == 1);
    REQUIRE(half.store().rows.at(0).status == core::AuditStatus::pending);
}

/* A command whose own fields are not a usable operation is refused before the store is asked anything: no nonce is
   opened, no row claimed and no request sent. */
TEST_CASE("channel_tg: a management call with a malformed key or target is refused before the store",
          "[channel_tg][management][RULE-ACCESS-08]") {
    testing::LogCapture log;
    Harness harness;

    /* docs/MEMORY.md § The management audit bounds the key at 128 characters; the constant and the sentence move
       together. */
    REQUIRE(tg::kMaxIdempotencyKey == 128);
    for (const auto& call : {command(""), command(std::string(129, 'a'))}) {
        const auto answer = harness.gate().run(call, harness.remove_contact()).result();
        REQUIRE(answer.status == core::ManagementStatus::refused);
        REQUIRE(answer.code == "invalid_operation");
        REQUIRE_FALSE(answer.confirmation.has_value());
    }
    auto no_target = command("cmd:1");
    no_target.target.id = 0;
    REQUIRE(harness.gate().run(no_target, harness.remove_contact()).result().code == "invalid_operation");
    auto wrong_profile = command("cmd:1");
    wrong_profile.target.kind = core::ManagementTarget::Kind::profile;
    wrong_profile.target.id = 7;
    REQUIRE(harness.gate().run(wrong_profile, harness.remove_contact()).result().code == "invalid_operation");

    REQUIRE(harness.store().rows.empty());
    REQUIRE(harness.store().confirmations.empty());
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.client().sent_function_ids().empty());
    REQUIRE_FALSE(log.line_containing(spdlog::level::warn, "not a usable operation").empty());

    /* The account's own profile is a target with no id, and its change is a confirmed operation. */
    const auto profile =
        harness.gate().run(command("cmd:2", "", core::ManagementOp::set_bio), harness.remove_contact()).result();
    REQUIRE(profile.status == core::ManagementStatus::refused);
    REQUIRE(profile.code == "confirmation_required");
}

/* A message operation acts inside the chat the owner's command came from and nowhere else: the gate refuses another
   chat by its own shape check, before a nonce, a row or a request — and a forward, the one operation whose target may
   differ, still needs its trigger chat. */
TEST_CASE("channel_tg: a message operation naming another chat is refused before the store",
          "[channel_tg][management][RULE-ACCESS-08]") {
    testing::LogCapture log;
    Harness harness;

    auto elsewhere = message_command("cmd:1");
    elsewhere.target.id = kOtherChat;
    const auto answer = harness.gate().run(elsewhere, harness.remove_contact()).result();
    REQUIRE(answer.status == core::ManagementStatus::refused);
    REQUIRE(answer.code == "invalid_operation");
    REQUIRE_FALSE(answer.confirmation.has_value());
    REQUIRE(harness.store().confirmations.empty());
    REQUIRE(harness.store().rows.empty());
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.client().sent_function_ids().empty());
    const auto events = harness.telemetry().management();
    REQUIRE(events.size() == 1);
    REQUIRE(events.at(0).second == core::ManagementStatus::refused);

    /* A forward from the trigger chat to another is the one that may name a different chat: its messages are read from
       the trigger chat and land in `target`, so it opens its confirmation like any destructive operation. */
    auto forward = message_command("cmd:2", core::ManagementOp::forward_messages);
    forward.target.id = kOtherChat;
    const auto landing = harness.gate().run(forward, harness.remove_contact()).result();
    REQUIRE(landing.status == core::ManagementStatus::refused);
    REQUIRE(landing.code == "confirmation_required");
    REQUIRE(harness.store().confirmations.size() == 1);
    REQUIRE(harness.store().confirmations.at(0).target.id == kOtherChat);

    /* With no trigger chat there is no scope to act inside, so not even a forward passes. */
    auto no_scope = message_command("cmd:3", core::ManagementOp::forward_messages);
    no_scope.target.id = kOtherChat;
    no_scope.trigger_chat_id = 0;
    const auto refused = harness.gate().run(no_scope, harness.remove_contact()).result();
    REQUIRE(refused.status == core::ManagementStatus::refused);
    REQUIRE(refused.code == "invalid_operation");
    REQUIRE(harness.runs() == 0);
    REQUIRE_FALSE(log.line_containing(spdlog::level::warn, "not a usable operation").empty());
}

/* A nonce nobody repeats is never consumed, so the sweep the next confirmation's open performs is the one moment its
   lapse is visible — and it is counted once, with no nonce and no target as a label. */
TEST_CASE("channel_tg: a confirmation that lapsed unused is swept by the next one and counted",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;

    const auto opened = harness.gate().run(command("cmd:1"), harness.remove_contact()).result();
    REQUIRE(opened.code == "confirmation_required");
    REQUIRE(harness.telemetry().confirmation_expiries() == 0);

    harness.advance(core::kConfirmationTtl.count() + 1);
    const auto next = harness.gate().run(command("cmd:2"), harness.remove_contact()).result();
    REQUIRE(next.code == "confirmation_required");
    REQUIRE(harness.store().confirmations.size() == 1);
    REQUIRE(harness.telemetry().confirmation_expiries() == 1);
}
