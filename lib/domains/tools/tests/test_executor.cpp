/** @file test_executor.cpp the tools domain's one execution path: the empty catalog, the argument gate, the per-call
    deadline and the result cap */

#include "core/tools/executor.hpp"
#include "executor/tool_executor.hpp"
#include "fakes/telemetry.hpp"
#include "log_capture.hpp"
#include "providers/tool_provider.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <spdlog/spdlog.h>
#include <cstddef>
#include <expected>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tools = aw::smlq_sfw::tools;
namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;

namespace {

/* The executor measures a call on an injected clock; the cases below do not read the numbers, so it is the real one.
   Named apart from `<ctime>`'s `clock`, whose overload would make the name unconvertible to the clock the ctor takes. */
std::chrono::steady_clock::time_point steady_now() {
    return std::chrono::steady_clock::now();
}

/* One call as the turn loop will make it: the model's id, the trace it belongs to, and the chat and sender whose
   authority it runs under. */
core::ToolInvocation call(std::string name, std::string arguments) {
    core::ToolInvocation invocation;
    invocation.trace_id = "0123456789abcdef";
    invocation.chat_id = 424242;
    invocation.sender_user_id = 77;
    invocation.call = core::ToolCall{"call_1", std::move(name), std::move(arguments)};
    return invocation;
}

/* The executor cuts a slow call rather than waiting for it, so the provider's own coroutine may still be finishing
   when the answer arrives; the case waits here, because its frame must die before the provider object it runs on. */
void wait_for(const std::atomic<bool>& done) {
    for (auto waited = 0; waited < 500 && !done.load(); ++waited) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    REQUIRE(done.load());
}

/* One tool a case registers: the spec it contributes, the answer it is scripted to give, and how often it ran. Its
   call id is stamped by the executor, so the answer leaves it empty. */
struct ProbeProvider final : tools::IToolProvider {
    core::ToolSpec spec{"probe", "answers what the case scripted", R"({"type":"object"})", {}};
    std::string answer;
    bool is_error = false;
    std::shared_ptr<std::atomic<int>> runs = std::make_shared<std::atomic<int>>(0);

    [[nodiscard]] std::vector<tools::CatalogEntry> tools() const override { return {{core::ToolName::unknown, spec}}; }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json, threading::CancellationToken) override {
        runs->fetch_add(1);
        co_return core::ToolResult{invocation.call.id, answer, is_error};
    }
};

/* A test-registered tool that would change state if it ran. The scope guard must be the executor's rather than each
   tool's, so a tool this build does not ship is covered the moment it is registered — the case reads `ran` to prove
   no out-of-scope call reached it. */
struct ActProvider final : tools::IToolProvider {
    std::shared_ptr<std::atomic<int>> ran = std::make_shared<std::atomic<int>>(0);

    [[nodiscard]] std::vector<tools::CatalogEntry> tools() const override {
        return {{core::ToolName::unknown,
                 {"block_peer", "blocks the peer of this chat", R"({"type":"object","properties":{}})", {}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json, threading::CancellationToken) override {
        ran->fetch_add(1);
        co_return core::ToolResult{invocation.call.id, R"({"ok":true})", false};
    }
};

/* A tool slower than its deadline, which honours the token the executor hands it: it ends as soon as the deadline
   lands, so the case's wait is short in practice. */
struct SlowProvider final : tools::IToolProvider {
    std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);

    [[nodiscard]] std::vector<tools::CatalogEntry> tools() const override {
        return {{core::ToolName::unknown, {"slow", "waits", "{}", {}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation, nlohmann::json, threading::CancellationToken cancel) override {
        bool cancelled = false;
        try {
            co_await tasks::async_sleep(std::chrono::seconds{5}, cancel);
        } catch (...) {
            cancelled = true;
        }
        done->store(true);
        if (cancelled) {
            co_return std::unexpected(core::Error{core::ErrorCode::tool_timeout, "the deadline cancelled it"});
        }
        co_return core::ToolResult{"", "late", false};
    }
};

/* A tool whose own machinery fails: the executor must answer an `Error`, never let the exception out of the call.
   The failure is the `co_return` expression because a value-returning coroutine may not flow off its end (MSVC C4033,
   an error under /WX); `failure()` throws before it can hand back a value, so the coroutine still ends in the
   exception. */
struct ThrowingProvider final : tools::IToolProvider {
    [[nodiscard]] std::vector<tools::CatalogEntry> tools() const override {
        return {{core::ToolName::unknown, {"broken", "throws", "{}", {}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation, nlohmann::json, threading::CancellationToken) override {
        co_await tasks::async_sleep(std::chrono::milliseconds{1});
        co_return failure();
    }

private:
    static std::expected<core::ToolResult, core::Error> failure() { throw std::runtime_error("the provider failed"); }
};

} // namespace

TEST_CASE("tools: the production executor serves an empty catalog", "[tools]") {
    const auto executor =
        tools::create_tool_executor(std::make_shared<core::ITelemetry>(), nullptr, nullptr, nullptr, nullptr);
    REQUIRE(executor != nullptr);

    const auto catalog = executor->list_tools("0123456789abcdef");
    REQUIRE(catalog.version == 0);
    REQUIRE(catalog.specs.empty());

    const auto answered = executor->execute(call("probe", "{}"), threading::CancellationToken{}).result();
    REQUIRE_FALSE(answered);
    REQUIRE(answered.error().code == core::ErrorCode::tool_unknown);
    REQUIRE(answered.error().trace_id == "0123456789abcdef");
}

TEST_CASE("tools: a registered tool is listed and answers under the call's id", "[tools]") {
    auto executor = std::make_shared<tools::ToolExecutor>(std::make_shared<core::ITelemetry>(), steady_now);
    auto probe = std::make_unique<ProbeProvider>();
    probe->answer = R"({"ok":true})";
    const auto runs = probe->runs;
    executor->add_provider(std::move(probe));

    const auto catalog = executor->list_tools({});
    REQUIRE(catalog.version == 1);
    REQUIRE(catalog.specs.size() == 1);
    REQUIRE(catalog.specs.front().name == "probe");
    REQUIRE(catalog.specs.front().parameters_json == R"({"type":"object"})");

    auto invocation = call("probe", R"({"chat":7})");
    invocation.call.id = "call_9";
    const auto answered = executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    REQUIRE(answered);
    REQUIRE(answered->call_id == "call_9");
    REQUIRE(answered->content == R"({"ok":true})");
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(runs->load() == 1);
}

TEST_CASE("tools: arguments that are not a JSON object never reach the provider", "[tools]") {
    auto executor = std::make_shared<tools::ToolExecutor>(std::make_shared<core::ITelemetry>(), steady_now);
    auto probe = std::make_unique<ProbeProvider>();
    const auto runs = probe->runs;
    executor->add_provider(std::move(probe));

    for (const auto* arguments : {"", "not json", "[]", "42", "\"text\""}) {
        const auto answered = executor->execute(call("probe", arguments), threading::CancellationToken{}).result();
        REQUIRE_FALSE(answered);
        REQUIRE(answered.error().code == core::ErrorCode::tool_arguments_invalid);
    }
    REQUIRE(runs->load() == 0);
}

TEST_CASE("tools: a tool past its deadline is cut, not waited for", "[tools]") {
    auto executor = std::make_shared<tools::ToolExecutor>(std::make_shared<core::ITelemetry>(), steady_now);
    auto slow = std::make_unique<SlowProvider>();
    const auto done = slow->done;
    executor->add_provider(std::move(slow));

    auto invocation = call("slow", "{}");
    invocation.timeout = std::chrono::milliseconds{20};
    const auto started = std::chrono::steady_clock::now();
    const auto answered = executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    REQUIRE_FALSE(answered);
    REQUIRE(answered.error().code == core::ErrorCode::tool_timeout);
    /* The answer came from the executor's own timer rather than the provider's five-second sleep, so the race is what
       this line pins: without it the case would hang instead of pass. */
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::seconds{1});
    wait_for(*done);
}

TEST_CASE("tools: a result over the cap is cut at a code point boundary", "[tools]") {
    const auto run = [](std::string answer) {
        auto executor = std::make_shared<tools::ToolExecutor>(std::make_shared<core::ITelemetry>(), steady_now);
        auto probe = std::make_unique<ProbeProvider>();
        probe->answer = std::move(answer);
        executor->add_provider(std::move(probe));
        return executor->execute(call("probe", "{}"), threading::CancellationToken{}).result();
    };

    /* The cap is 8,192 bytes and the two-byte é starts at byte 8,191: the cut keeps the bytes before it, so no half a
       code point survives. */
    const auto cut = run(std::string(8'191, 'a') + "\xC3\xA9" + std::string(200, 'b'));
    REQUIRE(cut);
    REQUIRE(cut->content == std::string(8'191, 'a'));

    /* Exactly at the cap is still a fit: the cut is the cap, not one byte short of it. */
    const auto fits = run(std::string(8'192, 'b'));
    REQUIRE(fits);
    REQUIRE(fits->content.size() == 8'192);
}

TEST_CASE("tools: a provider that throws is an unavailable tool, never a failed turn", "[tools]") {
    auto executor = std::make_shared<tools::ToolExecutor>(std::make_shared<core::ITelemetry>(), steady_now);
    executor->add_provider(std::make_unique<ThrowingProvider>());

    const auto answered = executor->execute(call("broken", "{}"), threading::CancellationToken{}).result();
    REQUIRE_FALSE(answered);
    REQUIRE(answered.error().code == core::ErrorCode::tool_unavailable);
}

/* The turn's scope, refused before any tool runs: the five spells below are the ways an argument leaves it — another
   chat, another user, an id the wrong type, and an id past int64 — and each is one `invalid_operation` result the model
   reads, one Warn naming the key, and one series under the registry's label. */
TEST_CASE("tools: a call naming another chat or user is refused before the tool runs", "[tools][RULE-ACCESS-09]") {
    auto telemetry = std::make_shared<tools_test::RecordingTelemetry>();
    auto executor = std::make_shared<tools::ToolExecutor>(telemetry, steady_now);
    auto act = std::make_unique<ActProvider>();
    const auto ran = act->ran;
    executor->add_provider(std::move(act));
    tools_test::LogCapture capture;

    struct Refusal {
        std::string arguments;
        /* The chat the call is made in: the turn's own, but for the wrapped id, which names a group's. */
        core::ChatId chat = 424242;
    };
    const auto refusals = std::vector<Refusal>{
        {R"({"chat_id":555001})"},
        {R"({"user_id":555002})"},
        {R"({"chat_id":"424242"})"},
        {R"({"user_id":77.5})"},
        /* An id past int64, read as a signed number, wraps to 2^64 minus a negative chat — a TDLib group's id — so
           this is the one wrap that names the turn's own chat: 2^64 - 1001234567890. */
        {R"({"chat_id":18446743072474983726})", -1001234567890},
    };
    for (const auto& refusal : refusals) {
        auto mine = call("block_peer", refusal.arguments);
        mine.chat_id = refusal.chat;
        const auto answered = executor->execute(std::move(mine), threading::CancellationToken{}).result();
        REQUIRE(answered);
        REQUIRE(answered->call_id == "call_1");
        REQUIRE(answered->is_error);
        REQUIRE(nlohmann::json::parse(answered->content).at("code") == "invalid_operation");
    }

    /* Nothing reached the tool, both counters name the registry's label, and no line carries a refused value. */
    REQUIRE(ran->load() == 0);
    REQUIRE(telemetry->scope_refused.size() == refusals.size());
    REQUIRE(telemetry->calls.size() == refusals.size());
    for (std::size_t index = 0; index < refusals.size(); ++index) {
        REQUIRE(telemetry->scope_refused.at(index) == core::ToolName::unknown);
        REQUIRE(telemetry->calls.at(index) == std::pair{core::ToolName::unknown, core::ToolStatus::refused});
    }
    const auto lines = capture.lines();
    const auto refused_lines = std::ranges::count_if(lines, [](const std::string& line) {
        return line.contains("tools: call refused") && line.starts_with("[warning] ");
    });
    REQUIRE(refused_lines == static_cast<std::ptrdiff_t>(refusals.size()));
    for (const auto& line : lines) {
        REQUIRE_FALSE(line.contains("555001"));
        REQUIRE_FALSE(line.contains("555002"));
        REQUIRE_FALSE(line.contains("424242"));
        REQUIRE_FALSE(line.contains("77.5"));
        REQUIRE_FALSE(line.contains("18446743072474983726"));
    }
    const auto warn = capture.line_containing(spdlog::level::warn, "argument=chat_id");
    REQUIRE_FALSE(warn.empty());
    REQUIRE(warn.contains("trace_id=0123456789abcdef"));
    REQUIRE(warn.contains("code=invalid_operation"));
}

TEST_CASE("tools: a call naming the turn's own chat and sender reaches the tool", "[tools][RULE-ACCESS-09]") {
    auto telemetry = std::make_shared<tools_test::RecordingTelemetry>();
    auto executor = std::make_shared<tools::ToolExecutor>(telemetry, steady_now);
    auto act = std::make_unique<ActProvider>();
    const auto ran = act->ran;
    executor->add_provider(std::move(act));

    const auto answered =
        executor->execute(call("block_peer", R"({"chat_id":424242,"user_id":77})"), threading::CancellationToken{})
            .result();
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(ran->load() == 1);
    REQUIRE(telemetry->scope_refused.empty());
    REQUIRE(telemetry->calls ==
            std::vector<std::pair<core::ToolName, core::ToolStatus>>{{core::ToolName::unknown, core::ToolStatus::ok}});
}
