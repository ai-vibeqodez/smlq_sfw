/** @file test_management_confirmation.cpp The turn pipeline's second step over the gate: the pending row's owner,
    chat and proposing key, its one-row opening, the explicit resume, the refusals and cancellation */

#include "management_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace core = aw::smlq_sfw::core;
using aw::smlq_sfw::channel_tg::management_test::command;
using aw::smlq_sfw::channel_tg::management_test::contact;
using aw::smlq_sfw::channel_tg::management_test::Harness;
using aw::smlq_sfw::channel_tg::management_test::kChat;
using aw::smlq_sfw::channel_tg::management_test::kOtherChat;
using aw::smlq_sfw::channel_tg::management_test::kOwner;
using aw::smlq_sfw::channel_tg::management_test::kStranger;
using aw::smlq_sfw::channel_tg::management_test::trace;

/* The conversational second step the turn pipeline drives: the pending row binds the owner, the chat that asked and the
   proposing call's own key; the explicit answer in that same chat resumes exactly that call, with no nonce in any
   answer, and nothing runs for another chat, operation, target or owner. */
TEST_CASE("channel_tg: an explicit owner answer in the same chat resumes the pending call once",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;

    auto proposal = command("cmd:proposal");
    proposal.origin_chat_id = kChat;
    const auto opened = harness.gate().run(proposal, harness.remove_contact()).result();
    REQUIRE(opened.status == core::ManagementStatus::refused);
    REQUIRE(opened.code == "confirmation_required");
    REQUIRE(harness.store().confirmations.size() == 1);
    const auto pending = harness.store().confirmations.at(0);
    REQUIRE(pending.chat_id == kChat);
    REQUIRE(pending.idempotency_key == "cmd:proposal");
    REQUIRE(pending.actor == kOwner);
    REQUIRE(harness.runs() == 0);

    /* The answer turn has its own key and trace; the pending call's own key and trace are what execute and audit. */
    auto answer = command("cmd:answer");
    answer.origin_chat_id = kChat;
    answer.owner_confirmed = true;
    const auto applied = harness.gate().run(answer, harness.remove_contact()).result();
    REQUIRE(applied.status == core::ManagementStatus::applied);
    REQUIRE(applied.code.empty());
    REQUIRE_FALSE(applied.confirmation.has_value());
    REQUIRE(harness.runs() == 1);
    REQUIRE(harness.store().confirmations.empty());
    REQUIRE(harness.store().rows.size() == 1);
    const auto& row = harness.store().rows.at(0);
    REQUIRE(row.idempotency_key == "cmd:proposal");
    REQUIRE(row.trace_id == trace());
    REQUIRE(row.confirmation_id == pending.nonce);

    /* A second answer, a replay of the answer and a repeated proposal never execute it again. */
    const auto second = harness.gate().run(answer, harness.remove_contact()).result();
    REQUIRE(second.status == core::ManagementStatus::refused);
    REQUIRE(second.code == "confirmation_expired");
    REQUIRE(harness.runs() == 1);
    auto replay = command("cmd:proposal");
    replay.origin_chat_id = kChat;
    const auto replayed = harness.gate().run(replay, harness.remove_contact()).result();
    REQUIRE(replayed.status == core::ManagementStatus::applied);
    REQUIRE(harness.runs() == 1);
}

/* A repeated proposal of the same step answers the row already open instead of opening a second one. */
TEST_CASE("channel_tg: a repeated proposal leaves exactly one pending confirmation",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;
    auto first = command("cmd:one");
    first.origin_chat_id = kChat;
    auto second = command("cmd:two");
    second.origin_chat_id = kChat;

    const auto one = harness.gate().run(first, harness.remove_contact()).result();
    const auto two = harness.gate().run(second, harness.remove_contact()).result();
    REQUIRE(one.code == "confirmation_required");
    REQUIRE(two.code == "confirmation_required");
    REQUIRE(one.confirmation.has_value());
    REQUIRE(two.confirmation.has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
    REQUIRE(one.confirmation->nonce == two.confirmation->nonce);
    REQUIRE(harness.store().confirmations.size() == 1);
    REQUIRE(harness.runs() == 0);

    /* Another operation waits for the open one to be answered: no second row, no claim and no run. */
    auto other = command("cmd:three", "", core::ManagementOp::block);
    other.origin_chat_id = kChat;
    const auto refused = harness.gate().run(other, harness.remove_contact()).result();
    REQUIRE(refused.status == core::ManagementStatus::refused);
    REQUIRE(refused.code == "invalid_operation");
    REQUIRE(harness.store().confirmations.size() == 1);
    REQUIRE(harness.store().rows.empty());
    REQUIRE(harness.runs() == 0);
}

/* The checkpoint's answer must match the open row's actor, chat, operation and target before anything is claimed. */
TEST_CASE("channel_tg: another chat, operation or target with an explicit answer runs nothing",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;
    auto proposal = command("cmd:proposal");
    proposal.origin_chat_id = kChat;
    REQUIRE(harness.gate().run(proposal, harness.remove_contact()).result().code == "confirmation_required");

    auto wrong_chat = command("cmd:chat");
    wrong_chat.origin_chat_id = kOtherChat;
    wrong_chat.owner_confirmed = true;
    const auto chat = harness.gate().run(wrong_chat, harness.remove_contact()).result();
    REQUIRE(chat.status == core::ManagementStatus::refused);
    REQUIRE(chat.code == "confirmation_expired");

    auto wrong_op = command("cmd:op", "", core::ManagementOp::block);
    wrong_op.origin_chat_id = kChat;
    wrong_op.owner_confirmed = true;
    const auto op = harness.gate().run(wrong_op, harness.remove_contact()).result();
    REQUIRE(op.status == core::ManagementStatus::refused);
    REQUIRE(op.code == "confirmation_expired");

    auto wrong_target = command("cmd:target");
    wrong_target.origin_chat_id = kChat;
    wrong_target.target.id = contact().id + 1;
    wrong_target.owner_confirmed = true;
    const auto target = harness.gate().run(wrong_target, harness.remove_contact()).result();
    REQUIRE(target.status == core::ManagementStatus::refused);
    REQUIRE(target.code == "confirmation_expired");

    /* A non-owner never reads or cancels it either. */
    const auto as_other = harness.gate().pending(trace(), kStranger, kChat).result();
    REQUIRE(as_other);
    REQUIRE_FALSE(as_other->has_value());
    auto cancel_other = harness.gate().cancel(trace(), kStranger, kChat).result();
    REQUIRE(cancel_other);
    REQUIRE_FALSE(*cancel_other);

    REQUIRE(harness.store().confirmations.size() == 1);
    REQUIRE(harness.runs() == 0);
    REQUIRE(harness.store().rows.empty());
}

/* The checkpoint reads the pending view without a nonce, and cancellation removes it without running anything. */
TEST_CASE("channel_tg: the checkpoint shows the pending view and cancellation removes it",
          "[channel_tg][management][RULE-ACCESS-08]") {
    Harness harness;
    auto proposal = command("cmd:proposal");
    proposal.origin_chat_id = kChat;
    const auto opened = harness.gate().run(proposal, harness.remove_contact()).result();
    REQUIRE(opened.confirmation.has_value());

    const auto view = harness.gate().pending(trace(), kOwner, kChat).result();
    REQUIRE(view);
    REQUIRE(view->has_value());
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIREs above are the check; Catch2's macro is opaque
    const auto& open = view->value();
    REQUIRE(open.op == core::ManagementOp::delete_contacts);
    REQUIRE(open.target.id == contact().id);

    const auto cancelled = harness.gate().cancel(trace(), kOwner, kChat).result();
    REQUIRE(cancelled);
    REQUIRE(*cancelled);
    REQUIRE(harness.store().confirmations.empty());
    REQUIRE(harness.runs() == 0);
    const auto gone = harness.gate().pending(trace(), kOwner, kChat).result();
    REQUIRE(gone);
    REQUIRE_FALSE(gone->has_value());

    /* An expired row is not shown as open, though the sweep remains the next opening's. */
    const auto again = harness.gate().run(proposal, harness.remove_contact()).result();
    REQUIRE(again.confirmation.has_value());
    harness.advance(core::kConfirmationTtl.count() + 1);
    const auto expired = harness.gate().pending(trace(), kOwner, kChat).result();
    REQUIRE(expired);
    REQUIRE_FALSE(expired->has_value());
}
