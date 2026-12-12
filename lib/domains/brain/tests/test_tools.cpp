/** @file test_tools.cpp The tool loop: the round, call, result and time bounds, the replay, the fallback, an unknown
    tool and invalid arguments as results the model reads, cancellation between rounds, the exposure bound and the
    retrieval mode a catalog over it is answered through */

#include "tools/find_tools.hpp"
#include "tools/tool_exposure.hpp"
#include "tools_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace btools = testing::tooled;
namespace btesting = testing;
using btools::call;
using btools::Rig;
using btools::spec;
using btools::tool_content;
using btools::turn;

namespace {

/* Nine short tools: over the eight-tool bound, so a case that wants the retrieval mode has it. */
std::vector<core::ToolSpec> nine_tools(std::size_t description_chars = 10) {
    std::vector<core::ToolSpec> specs;
    specs.reserve(9);
    for (int index = 0; index < 9; ++index)
        specs.push_back(spec("tool" + std::to_string(index), description_chars));
    return specs;
}

/* The embedding a case ranks with: the intent's query shares its direction with the tool named `best`, and every
   other tool points another way. */
std::function<std::expected<std::vector<float>, core::Error>(std::string_view)> ranks(std::string_view best) {
    return [best = std::string{best}](std::string_view input) -> std::expected<std::vector<float>, core::Error> {
        return input.starts_with("Действие: ") || input.starts_with(best) ? std::vector<float>{1.0F, 0.0F}
                                                                          : std::vector<float>{0.0F, 1.0F};
    };
}

} // namespace

/* A plain reply is one round, no calls, no tools payload as far as the model is concerned — and that one round is
   asked as a stream, because with nothing to call it can only be the reply itself. */
TEST_CASE("brain: a text reply is one round, no tool call and a stream", "[brain][tools]") {
    Rig r;
    r.llm->replies.push_back(turn("Привет", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.published() == std::vector<std::string>{"Привет"});
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.llm->streams.load() == 1);
    REQUIRE(r.telemetry->tool_rounds.load() == 1);
    REQUIRE(r.executor->invocations.empty());
    REQUIRE(r.llm->seen.front().size() == 2); /* the persona and the message */
}

/* The loop: the model asks, the call runs under the trigger's chat and sender, and its result is replayed as one
   `role: "tool"` message under the call's own id before the model is asked again. */
TEST_CASE("brain: a tool call runs and its result is replayed before the next generation", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look")}));
    r.llm->replies.push_back(turn("нашла", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.published() == std::vector<std::string>{"нашла"});
    REQUIRE(r.telemetry->tool_rounds.load() == 2);
    /* A catalog the model may call is never streamed: a round that asks for work has text that is context. */
    REQUIRE(r.llm->streams.load() == 0);
    REQUIRE(r.llm->exposed.front().size() == 1);
    REQUIRE(r.llm->exposed.at(1).size() == 1);
    REQUIRE(r.executor->invocations.size() == 1);
    const auto& invocation = r.executor->invocations.front();
    REQUIRE(invocation.trace_id == "0123456789abcdef");
    REQUIRE(invocation.chat_id == 77);
    REQUIRE(invocation.sender_user_id == 424242);
    REQUIRE(invocation.call.name == "look");
    REQUIRE(invocation.timeout == std::chrono::milliseconds{10'000});
    /* The second request carries the call turn and its answer, in that order. */
    const auto& replay = r.llm->seen.at(1);
    REQUIRE(replay.size() == 4);
    REQUIRE(replay.at(2).role == "assistant");
    REQUIRE(replay.at(2).tool_calls.size() == 1);
    REQUIRE(replay.at(2).tool_calls.front().id == "c1");
    REQUIRE(replay.at(3).role == "tool");
    REQUIRE(replay.at(3).tool_call_id == "c1");
    REQUIRE(replay.at(3).content == R"({"ok":true})");
}

/* Every call id is answered even when the server omitted or repeated one: the loop synthesizes the id from the round
   and the call, so the replay correlates by construction. */
TEST_CASE("brain: a missing or repeated call id is synthesized and every call is answered", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("", "look"), call("", "look")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.executor->invocations.size() == 2);
    REQUIRE(r.executor->invocations.at(0).call.id == "call_1_0");
    REQUIRE(r.executor->invocations.at(1).call.id == "call_1_1");
    const auto& replay = r.llm->seen.at(1);
    REQUIRE(replay.at(2).tool_calls.size() == 2);
    REQUIRE(replay.at(2).tool_calls.at(0).id == "call_1_0");
    REQUIRE(replay.at(2).tool_calls.at(1).id == "call_1_1");
    REQUIRE(replay.at(3).tool_call_id == "call_1_0");
    REQUIRE(replay.at(4).tool_call_id == "call_1_1");
}

/* A tool that refuses is read by the model and corrected from: an unknown name and invalid arguments are error
   results, never the chat's business and never a failed turn. */
TEST_CASE("brain: an unknown tool and invalid arguments are results the model corrects from", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.executor->fail = [](const core::ToolInvocation& invocation) -> std::optional<core::ErrorCode> {
        return invocation.call.name == "nope" ? core::ErrorCode::tool_unknown : core::ErrorCode::tool_arguments_invalid;
    };
    r.llm->replies.push_back(turn("", {call("c1", "nope"), call("c2", "look")}));
    r.llm->replies.push_back(turn("попробую иначе", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.published() == std::vector<std::string>{"попробую иначе"});

    /* The loop's own answers to the two failures: each names its code, which is what the model reads. */
    const auto& replay = r.llm->seen.at(1);
    REQUIRE(tool_content(replay, "c1").contains("tool_unknown"));
    REQUIRE(tool_content(replay, "c2").contains("tool_arguments_invalid"));
}

/* Five calls in one turn: four run, and the fifth is answered with `tool_calls_exceeded` so its id is not left
   dangling in the replay. The client's own validator refuses more than four, so this is the loop's second line. */
TEST_CASE("brain: a round runs four calls and answers the rest with the exceeded error", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(
        turn("", {call("c1", "look"), call("c2", "look"), call("c3", "look"), call("c4", "look"), call("c5", "look")}));
    r.llm->replies.push_back(turn("хватит", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.executor->invocations.size() == 4);
    /* Every call carries the turn's own chat, message and sender, which is what a tool acts on: the model's arguments
       name no chat, so there is nothing for it to point elsewhere (RULE-ACCESS-09). */
    for (const auto& invocation : r.executor->invocations) {
        REQUIRE(invocation.chat_id == 77);
        REQUIRE(invocation.message_id == 5);
        REQUIRE(invocation.sender_user_id == 424242);
    }
    const auto& replay = r.llm->seen.at(1);
    REQUIRE(tool_content(replay, "c5").contains("tool_calls_exceeded"));
}

/* The result budget is the message's, not the call's: a long result is cut at a character boundary to what is left,
   and a call with nothing left is answered with an explicit budget error rather than being left unanswered. */
TEST_CASE("brain: the result budget cuts a long result and answers the calls after it", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.executor->answer = [](const core::ToolInvocation& invocation) {
        return invocation.call.id == "c1" ? std::string(1800, 'a') : std::string(2700, 'b');
    };
    r.llm->replies.push_back(turn("", {call("c1", "look"), call("c2", "look"), call("c3", "look")}));
    r.llm->replies.push_back(turn("ок", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    const auto& replay = r.llm->seen.at(1);
    /* c1 used 600 of the 1,000-token budget; c2's 900 is cut to the 400 left, which is 1,200 characters. */
    REQUIRE(tool_content(replay, "c1").size() == 1800);
    REQUIRE(tool_content(replay, "c2").size() == 1200);
    REQUIRE(tool_content(replay, "c3").contains("budget"));
}

/* The round bound: a model that keeps asking is stopped by the setting, and the reply it never wrote is the fixed
   fallback — never silence. */
TEST_CASE("brain: the round bound ends the turn with the fallback when no text was ever written", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look")}));
    r.llm->replies.push_back(turn("", {call("c2", "look")}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(2, cancel) == nullptr);

    REQUIRE(r.published() == std::vector<std::string>{std::string{TurnPipeline::kFallbackReply}});
    REQUIRE(r.llm->reply_calls.load() == 2);
    REQUIRE(r.telemetry->tool_rounds.load() == 2);
    /* Two rounds, but the second turn's call has no generation left to read it: one call ran. */
    REQUIRE(r.executor->invocations.size() == 1);
}

/* The round bound with text in hand: the last text the model wrote is the reply, because it is a better answer than
   an apology about a loop it never saw. */
TEST_CASE("brain: the round bound keeps the last text the model wrote", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look")}));
    r.llm->replies.push_back(turn("почти", {call("c2", "look")}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(2, cancel) == nullptr);

    REQUIRE(r.published() == std::vector<std::string>{"почти"});
    REQUIRE(r.executor->invocations.size() == 1);
}

/* The message's ninety seconds: the loop stops asking once it has spent them, before another generation. */
TEST_CASE("brain: the message's time budget stops the loop between rounds", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look")}));
    r.llm->after_reply = [clock = r.clock] { clock->advance(std::chrono::milliseconds{95'000}); };
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.executor->invocations.empty());
    REQUIRE(r.published() == std::vector<std::string>{std::string{TurnPipeline::kFallbackReply}});
}

/* The per-tool deadline is ten seconds, narrowed by what the message has left, so a tool can never outlive the turn
   that asked for it. */
TEST_CASE("brain: the per-tool deadline is ten seconds narrowed by the message budget", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look")}));
    r.llm->replies.push_back(turn("готово", {}));
    r.llm->after_reply = [clock = r.clock] { clock->advance(std::chrono::milliseconds{85'000}); };
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.executor->invocations.size() == 1);
    REQUIRE(r.executor->invocations.front().timeout == std::chrono::milliseconds{5'000});
}

/* Cancellation between rounds is the shutdown path: no call runs and nothing is published, because the turn is gone
   and no one is left to read a result. */
TEST_CASE("brain: cancellation between rounds executes nothing and publishes nothing", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs.push_back(spec("look"));
    r.llm->replies.push_back(turn("", {call("c1", "look")}));
    aw::tpl::threading::CancellationTokenSource cancel;
    r.llm->after_reply = [&cancel] { cancel.cancel(); };
    REQUIRE(r.run(4, cancel) != nullptr);

    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.executor->invocations.empty());
    REQUIRE(r.published().empty());
    /* The attempt is still the loop's one observation. */
    REQUIRE(r.telemetry->tool_rounds.load() == 1);
}

/* The mode is the catalog's size against the prompt's reserve: a catalog that fits is offered whole, one over either
   bound offers the metatool alone and a turn that never looks up never embeds the index. */
TEST_CASE("brain: a catalog that fits is exposed whole, one over the bound offers the metatool", "[brain][tools]") {
    Rig r;
    for (int index = 0; index < 5; ++index)
        r.executor->catalog.specs.push_back(spec("small" + std::to_string(index), 10));
    r.llm->replies.push_back(turn("ok", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.llm->exposed.front().size() == 5);
    REQUIRE(r.llm->embeds.load() == 0);

    /* Nine tools is over the eight-tool bound. */
    r.executor->catalog.specs = nine_tools();
    r.llm->replies.push_back(turn("ok", {}));
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.llm->exposed.back().size() == 1);
    REQUIRE(r.llm->exposed.back().front().name == kFindToolsName);

    /* One long description alone spends the character bound. */
    r.executor->catalog.specs = {spec("huge", 5000)};
    r.llm->replies.push_back(turn("ok", {}));
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.llm->exposed.back().front().name == kFindToolsName);
    REQUIRE(tool_mode(core::ToolCatalog{.version = 1, .specs = {spec("a")}}) == ToolMode::static_catalog);
}

/* A lookup replaces the exposure for the next request: the metatool plus the best names, best first, and the tool
   itself never reaches the executor. */
TEST_CASE("brain: a lookup replaces the exposure with the metatool and the tools it found", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->embed_of = ranks("tool3");
    r.llm->replies.push_back(turn("", {call("c1", std::string{kFindToolsName}, R"({"intent":"найди третий"})")}));
    r.llm->replies.push_back(turn("", {call("c2", "tool3")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.published() == std::vector<std::string>{"готово"});

    /* Round 1 offers the metatool alone; one lookup costs one build (nine entries) and one query embedding. */
    REQUIRE(r.llm->exposed.size() == 3);
    REQUIRE(r.llm->exposed.at(0).size() == 1);
    REQUIRE(r.llm->embeds.load() == 10);
    /* The next request is the metatool and the three found tools, best first. */
    REQUIRE(r.llm->exposed.at(1).size() == 4);
    REQUIRE(r.llm->exposed.at(1).at(0).name == kFindToolsName);
    REQUIRE(r.llm->exposed.at(1).at(1).name == "tool3");
    /* The found tool runs, and the exposure after it is the one the lookup made. */
    REQUIRE(r.executor->invocations.size() == 1);
    REQUIRE(r.executor->invocations.front().call.name == "tool3");
    REQUIRE(r.llm->exposed.at(2).size() == 4);
    /* The model read the names it may call, and the lookup is one counter and one latency under its label. */
    REQUIRE(tool_content(r.llm->seen.at(1), "c1").contains("tool3"));
    REQUIRE(r.telemetry->tool_lookups.at(static_cast<std::size_t>(core::ToolLookupStatus::ok)).load() == 1);
    REQUIRE(r.telemetry->tool_calls.at(static_cast<std::size_t>(core::ToolName::find_tools)).load() == 1);
}

/* The reference's duplicate-call lesson: one lookup a round and two a message, and the rest are error results that
   never run. */
TEST_CASE("brain: one lookup a round and two a message", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->embed_of = ranks("tool0");
    const auto lookup = [](std::string id) {
        return call(std::move(id), std::string{kFindToolsName}, R"({"intent":"найди"})");
    };
    /* Two lookups in one round: the second is answered and never run. */
    r.llm->replies.push_back(turn("", {lookup("c1"), lookup("c2")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(tool_content(r.llm->seen.at(1), "c2").contains("tool_calls_exceeded"));
    /* One build and one query: the duplicate cost no embedding. */
    REQUIRE(r.llm->embeds.load() == 10);

    /* Three lookups across three rounds: the third is over the message's two. */
    Rig three;
    three.executor->catalog.specs = nine_tools();
    three.llm->embed_of = ranks("tool0");
    three.llm->replies.push_back(turn("", {lookup("c1")}));
    three.llm->replies.push_back(turn("", {lookup("c2")}));
    three.llm->replies.push_back(turn("", {lookup("c3")}));
    three.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource second;
    REQUIRE(three.run(4, second) == nullptr);
    REQUIRE(tool_content(three.llm->seen.at(3), "c3").contains("tool_calls_exceeded"));
    /* One build and two queries. */
    REQUIRE(three.llm->embeds.load() == 11);
}

/* Only the round's exposure is addressable: a tool the catalog ships but the lookup did not name is unknown, and the
   executor never sees it. */
TEST_CASE("brain: a catalog tool outside the round's exposure is unknown", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->replies.push_back(turn("", {call("c1", "tool0")}));
    r.llm->replies.push_back(turn("не могу", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(tool_content(r.llm->seen.at(1), "c1").contains("tool_unknown"));
    REQUIRE(r.executor->invocations.empty());
    REQUIRE(r.llm->embeds.load() == 0);
}

/* An embedder that cannot build the index leaves the model the whole catalog: retrieval is enrichment, and the reply
   is never blocked by it. */
TEST_CASE("brain: a lookup that cannot be built exposes every tool", "[brain][tools]") {
    btesting::LogCapture logs;
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->embed_of = [](std::string_view) -> std::expected<std::vector<float>, core::Error> {
        return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "scripted"});
    };
    r.llm->replies.push_back(turn("", {call("c1", std::string{kFindToolsName}, R"({"intent":"найди"})")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);
    REQUIRE(r.published() == std::vector<std::string>{"готово"});

    const auto content = tool_content(r.llm->seen.at(1), "c1");
    REQUIRE(content.contains(R"("fallback":true)"));
    REQUIRE(content.contains(R"("found_tools":[])"));
    /* Every real tool, and the metatool is not one of them any more. */
    REQUIRE(r.llm->exposed.at(1).size() == 9);
    REQUIRE(r.telemetry->tool_lookups.at(static_cast<std::size_t>(core::ToolLookupStatus::fallback)).load() == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: tool lookup").empty());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "status=fallback").empty());
}

/* No ranking is the same answer as a failed build: the model is handed the whole catalog and told why. */
TEST_CASE("brain: an empty lookup exposes every tool", "[brain][tools]") {
    btesting::LogCapture logs;
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->embed_of = [](std::string_view input) -> std::expected<std::vector<float>, core::Error> {
        return input.starts_with("Действие: ") ? std::vector<float>{0.0F, 0.0F} : std::vector<float>{1.0F, 0.0F};
    };
    r.llm->replies.push_back(turn("", {call("c1", std::string{kFindToolsName}, R"({"intent":"найди"})")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(tool_content(r.llm->seen.at(1), "c1").contains(R"("fallback":true)"));
    REQUIRE(r.llm->exposed.at(1).size() == 9);
    REQUIRE(r.telemetry->tool_lookups.at(static_cast<std::size_t>(core::ToolLookupStatus::empty)).load() == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: tool lookup").empty());
}

/* The metatool's own gate: a key it does not name, a missing or empty intent, a wrong type and a range outside the
   description are the same refusal, and none of them runs a lookup. */
TEST_CASE("brain: a metatool call with invalid arguments runs no lookup", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->replies.push_back(turn("", {call("c1", std::string{kFindToolsName}, R"({"intent":""})"),
                                       call("c2", std::string{kFindToolsName}, R"({"intent":"x","extra":1})"),
                                       call("c3", std::string{kFindToolsName}, R"({"mood":"x"})")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    for (const auto* id : {"c1", "c2", "c3"})
        REQUIRE(tool_content(r.llm->seen.at(1), id).contains("tool_arguments_invalid"));
    REQUIRE(r.llm->embeds.load() == 0);
    for (const auto status :
         {core::ToolLookupStatus::ok, core::ToolLookupStatus::empty, core::ToolLookupStatus::fallback})
        REQUIRE(r.telemetry->tool_lookups.at(static_cast<std::size_t>(status)).load() == 0);
    /* The exposure is unchanged: no lookup, no swap. */
    REQUIRE(r.llm->exposed.at(1).size() == 1);
}

/* A found tool that would not fit the exposed payload is dropped rather than overrunning it; the model may still
   name it, and the answer is the self-correctable unknown. */
TEST_CASE("brain: a found tool that does not fit the exposure is dropped", "[brain][tools]") {
    Rig r;
    r.executor->catalog.specs = nine_tools(900);
    r.llm->embed_of = ranks("tool0");
    r.llm->replies.push_back(turn("", {call("c1", std::string{kFindToolsName}, R"({"intent":"найди"})")}));
    r.llm->replies.push_back(turn("", {call("c2", "tool0")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE(r.llm->exposed.at(1).size() == 1);
    REQUIRE(r.llm->exposed.at(1).front().name == kFindToolsName);
    REQUIRE(payload_chars(r.llm->exposed.at(1)) <= kMaxExposedChars);
    /* The lookup named it, the exposure did not carry it, and the call is answered without running. */
    REQUIRE(tool_content(r.llm->seen.at(1), "c1").contains("tool0"));
    REQUIRE(tool_content(r.llm->seen.at(2), "c2").contains("tool_unknown"));
    REQUIRE(r.executor->invocations.empty());
}

/* What a lookup logs: the found names and the status, never the intent the model wrote. */
TEST_CASE("brain: a lookup logs its names and status, never the intent", "[brain][tools]") {
    btesting::LogCapture logs;
    Rig r;
    r.executor->catalog.specs = nine_tools();
    r.llm->embed_of = ranks("tool0");
    r.llm->replies.push_back(turn("", {call("c1", std::string{kFindToolsName}, R"({"intent":"секретный замысел"})")}));
    r.llm->replies.push_back(turn("готово", {}));
    aw::tpl::threading::CancellationTokenSource cancel;
    REQUIRE(r.run(4, cancel) == nullptr);

    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "brain: tool lookup").empty());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "tools=tool0").empty());
    for (const auto level : {spdlog::level::trace, spdlog::level::debug, spdlog::level::info, spdlog::level::warn,
                             spdlog::level::err, spdlog::level::critical}) {
        REQUIRE(logs.line_containing(level, "секретный").empty());
        REQUIRE(logs.line_containing(level, "Действие:").empty());
    }
}

} // namespace aw::smlq_sfw::brain
