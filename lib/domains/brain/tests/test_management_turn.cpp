/** @file test_management_turn.cpp The turn's confirmation checkpoint: the interrupt it records, the owner's explicit
    answer through the narrow seam, cancellation, and the one journal step per executed tool call */

#include "tools_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace btools = testing::tooled;
using btools::call;
using btools::RecordingTrace;
using btools::Rig;
using btools::spec;
using btools::turn;

namespace {

/* The turn checkpoint's narrow seam, scripted: one pending view for this owner and chat, and a cancellation that
   removes it. The channel's gate owns the real row; this rig only proves the pipeline reads and asks it. */
class FakeCheckpoint final : public core::IConfirmationCheckpoint {
public:
    std::optional<core::PendingConfirmationView> view;
    std::vector<std::pair<core::UserId, core::ChatId>> asked;
    std::vector<std::pair<core::UserId, core::ChatId>> cancelled;

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::optional<core::PendingConfirmationView>, core::Error>>
    pending(core::TraceId, core::UserId actor, core::ChatId chat_id) override {
        asked.emplace_back(actor, chat_id);
        co_return view;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    cancel(core::TraceId, core::UserId actor, core::ChatId chat_id) override {
        cancelled.emplace_back(actor, chat_id);
        if (!view) co_return false;
        view.reset();
        co_return true;
    }
};

} // namespace

/* A destructive proposal stops the loop before any generation reads its result: the pipeline publishes the fixed ask
   and records both the tool call that ran and the interrupt, with names only. */
TEST_CASE("brain: a confirmation-first tool call asks the owner and records confirm_interrupt",
          "[brain][management][RULE-ACCESS-08]") {
    Rig r;
    r.trace = std::make_shared<RecordingTrace>();
    r.executor->catalog.specs.push_back(spec("block"));
    r.executor->confirmation = [](const core::ToolInvocation&) { return true; };
    r.llm->replies.push_back(turn("", {call("c1", "block", R"({"user_id":301})")}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.executor->invocations.size() == 1);
    REQUIRE_FALSE(r.executor->invocations.front().owner_confirmed);
    REQUIRE(r.published().size() == 1);
    REQUIRE(r.published().front().find("подтверждаю") != std::string::npos);
    REQUIRE(r.published().front().find("block") != std::string::npos);

    const auto tools = r.trace->of(core::TurnStepKind::tool_exec);
    REQUIRE(tools.size() == 1);
    REQUIRE(tools.front().tool_calls == std::vector<std::string>{"block"});
    const auto interrupts = r.trace->of(core::TurnStepKind::confirm_interrupt);
    REQUIRE(interrupts.size() == 1);
    REQUIRE(interrupts.front().tool_calls == std::vector<std::string>{"block"});
}

/* The owner's explicit word in the same chat is what lets the next tool call carry the gate's resume flag; without the
   word the same call is an ordinary proposal. */
TEST_CASE("brain: an explicit owner confirmation marks the next tool call owner_confirmed",
          "[brain][management][RULE-ACCESS-08]") {
    Rig r;
    r.husband = 424242;
    r.trace = std::make_shared<RecordingTrace>();
    auto checkpoint = std::make_shared<FakeCheckpoint>();
    r.confirmations = checkpoint;
    r.executor->catalog.specs.push_back(spec("block"));
    r.executor->confirmation = [](const core::ToolInvocation& invocation) { return !invocation.owner_confirmed; };
    r.llm->replies.push_back(turn("", {call("c1", "block", R"({"user_id":301})")}));
    r.llm->replies.push_back(turn("", {call("c2", "block", R"({"user_id":301})")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;

    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.executor->invocations.size() == 1);
    REQUIRE_FALSE(r.executor->invocations.front().owner_confirmed);
    REQUIRE(r.published().front().find("подтверждаю") != std::string::npos);

    checkpoint->view = core::PendingConfirmationView{.op = core::ManagementOp::block,
                                                     .target = {.kind = core::ManagementTarget::Kind::user, .id = 301},
                                                     .expires_at = {}};
    r.message_text = "подтверждаю";
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.executor->invocations.size() == 2);
    REQUIRE(r.executor->invocations.back().owner_confirmed);
    REQUIRE(r.published().back() == "готово");
    REQUIRE(checkpoint->asked == std::vector<std::pair<core::UserId, core::ChatId>>{{424242, 77}});
}

/* The owner's cancellation removes the pending row and answers without a generation: nothing runs. */
TEST_CASE("brain: an explicit owner cancellation clears the pending row and runs no tool",
          "[brain][management][RULE-ACCESS-08]") {
    Rig r;
    r.husband = 424242;
    r.trace = std::make_shared<RecordingTrace>();
    auto checkpoint = std::make_shared<FakeCheckpoint>();
    checkpoint->view = core::PendingConfirmationView{.op = core::ManagementOp::block,
                                                     .target = {.kind = core::ManagementTarget::Kind::user, .id = 301},
                                                     .expires_at = {}};
    r.confirmations = checkpoint;
    r.executor->catalog.specs.push_back(spec("block"));
    r.message_text = "отмена";
    aw::tpl::threading::CancellationTokenSource cancel;

    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.llm->reply_calls.load() == 0);
    REQUIRE(r.executor->invocations.empty());
    REQUIRE(r.published() == std::vector<std::string>{"Отменил."});
    REQUIRE(checkpoint->cancelled == std::vector<std::pair<core::UserId, core::ChatId>>{{424242, 77}});
}

/* One step per call that actually ran, named by the registered tool only; a turn that never calls a tool records none. */
TEST_CASE("brain: the journal records one tool_exec step per executed tool call", "[brain][tools][RULE-ACCESS-08]") {
    Rig r;
    r.trace = std::make_shared<RecordingTrace>();
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look"), call("c2", "look")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    const auto tools = r.trace->of(core::TurnStepKind::tool_exec);
    REQUIRE(tools.size() == 2);
    REQUIRE(tools.at(0).tool_calls == std::vector<std::string>{"look"});
    REQUIRE(tools.at(1).tool_calls == std::vector<std::string>{"look"});
    REQUIRE(r.trace->of(core::TurnStepKind::confirm_interrupt).empty());
}

} // namespace aw::smlq_sfw::brain
