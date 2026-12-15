/** @file llm_test.cpp scripted transport: the request shapes (plain, tools, replay), every retry path and the worker's
    two bounds. The validator's own answers are validator_test.cpp's and the transport's body ceiling lives in
    infra/http's tests — one file, one responsibility */

#include "http/http_worker.hpp"
#include "llm/llama_client.hpp"

#include "completion_fake.hpp"
#include "core/trace_id.hpp"
#include "transport_fake.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace cllm = aw::smlq_sfw::core::llm;
namespace tel = aw::smlq_sfw::telemetry;
using aw::tpl::threading::tasks::Task;
using aw::tpl::threading::tasks::TaskGroup;
namespace aw::smlq_sfw::infra::llm {
namespace {

using testing::envelope;
using testing::ok;
using testing::trace;

LlamaClientOptions options() {
    LlamaClientOptions o;
    o.providers.push_back(ProviderOptions{"local", "http://llama-server-cpu:6969", {}, "gemma-test", std::nullopt});
    /* The backoff is real time; keep the test instant. */
    o.retry_delays = {std::chrono::milliseconds{1}, std::chrono::milliseconds{1}};
    return o;
}

cllm::GenerateRequest request() {
    cllm::GenerateRequest r;
    r.trace_id = trace();
    r.messages = {{.role = "system", .content = "you are a test", .tool_calls = {}, .tool_call_id = {}},
                  {.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    return r;
}

/* One worker call, awaited from a coroutine: the awaiter's refusal is only reachable through co_await, so the test
   drives it the way LlamaClient does. Pointers, not references: a coroutine's frame outlives its parameters, and the
   guideline that forbids a reference there is right — a pointer makes the ownership the caller's, visibly. */
Task<int> runs_on(http::HttpWorker* worker, std::atomic<bool>* ran) {
    co_return co_await worker->run([ran] {
        ran->store(true);
        return 7;
    });
}

} // namespace

/* The request is the LLM reply contract: the model, the messages in order and the sampling — and no schema, because a
   reply is a plain text turn now. Compared field by field so a drift from docs/LLM.md § The reply contract fails
   here. */
TEST_CASE("llm: a plain reply request carries the model, the messages and the sampling, and no schema", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("Привет!"));
    LlamaClient client(transport, options(), 1);
    REQUIRE(client.generate(request(), {}).result());
    REQUIRE(transport->calls.load() == 1);
    REQUIRE(transport->urls.front() == "http://llama-server-cpu:6969/v1/chat/completions");
    const auto body = nlohmann::json::parse(transport->bodies.front());
    REQUIRE(body.at("model") == "gemma-test");
    REQUIRE(body.at("temperature") == 0.7);
    REQUIRE(body.at("top_p") == 0.9);
    REQUIRE(body.at("max_tokens") == 1024);
    REQUIRE(body.at("stream") == false);
    REQUIRE(body.at("messages").size() == 2);
    REQUIRE(body.at("messages").at(0) == nlohmann::json{{"role", "system"}, {"content", "you are a test"}});
    REQUIRE(body.at("messages").at(1) == nlohmann::json{{"role", "user"}, {"content", "hello"}});
    REQUIRE_FALSE(body.contains("response_format"));
    REQUIRE_FALSE(body.contains("tools"));
    REQUIRE(body.size() == 6);
}

/* A tool request carries the native payload the deployed template renders, and no `response_format`: llama.cpp
   applies one grammar per request, so the two never travel together. */
TEST_CASE("llm: a tool request carries the native tools, the automatic choice and no response_format", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("проверю"));
    LlamaClient client(transport, options(), 1);
    auto with_tools = request();
    with_tools.tools.push_back(core::ToolSpec{"look", "посмотреть вокруг", R"({"type":"object"})", "взгляд, обзор"});
    REQUIRE(client.generate(with_tools, {}).result());

    const auto body = nlohmann::json::parse(transport->bodies.front());
    REQUIRE_FALSE(body.contains("response_format"));
    REQUIRE(body.at("tool_choice") == "auto");
    REQUIRE(body.at("parallel_tool_calls") == true);
    REQUIRE(body.at("tools").size() == 1);
    const auto& function = body.at("tools").at(0).at("function");
    REQUIRE(body.at("tools").at(0).at("type") == "function");
    REQUIRE(function.at("name") == "look");
    REQUIRE(function.at("description") == "посмотреть вокруг");
    REQUIRE(function.at("parameters") == nlohmann::json{{"type", "object"}});
    /* The spec's retrieval tags are Brain's to embed and never the model's to read: the function carries exactly the
       three fields the wire contract names. */
    REQUIRE(function.size() == 3);
    REQUIRE_FALSE(body.dump().contains("взгляд"));
    REQUIRE(body.size() == 9);
}

/* The replay: an assistant turn carries the calls it asked for, and the tool turns that answer them carry the ids, in
   the shape the reply template renders. */
TEST_CASE("llm: an assistant call turn and its results are replayed under their ids", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("готово"));
    LlamaClient client(transport, options(), 1);
    auto replay = request();
    replay.tools.push_back(core::ToolSpec{"look", "посмотреть", R"({"type":"object"})", "взгляд"});
    replay.messages.push_back(core::llm::ChatMessage{.role = "assistant",
                                                     .content = "",
                                                     .tool_calls = {core::ToolCall{"c1", "look", R"({"q":"x"})"}},
                                                     .tool_call_id = {}});
    replay.messages.push_back(
        core::llm::ChatMessage{.role = "tool", .content = R"({"ok":true})", .tool_calls = {}, .tool_call_id = "c1"});
    REQUIRE(client.generate(replay, {}).result());

    const auto messages = nlohmann::json::parse(transport->bodies.front()).at("messages");
    REQUIRE(messages.size() == 4);
    REQUIRE(messages.at(1) == nlohmann::json{{"role", "user"}, {"content", "hello"}});
    const auto& assistant = messages.at(2);
    REQUIRE(assistant.at("role") == "assistant");
    REQUIRE(assistant.at("tool_calls").size() == 1);
    REQUIRE(assistant.at("tool_calls").at(0) ==
            nlohmann::json{
                {"id", "c1"}, {"type", "function"}, {"function", {{"name", "look"}, {"arguments", R"({"q":"x"})"}}}});
    REQUIRE(messages.at(3) == nlohmann::json{{"role", "tool"}, {"content", R"({"ok":true})"}, {"tool_call_id", "c1"}});
}

/* Pins the numbers docs/LLM.md § Deadlines and retries states: "a 2 s connect and a 45 s total deadline per attempt,
   and at most two retries — after 250 ms, then 1 s" and "`max_tokens 1024`". Change both, in one commit. */
TEST_CASE("llm: min_timeout is a lower bound for a bounded chat attempt and a stream", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("Привет!"));
    auto o = options();
    o.min_timeout = std::chrono::milliseconds{90'000};
    LlamaClient client(transport, std::move(o), 1);
    auto bounded = request();
    bounded.bound = cllm::GenerateBound{std::chrono::milliseconds{10'000}, 0, 32};
    REQUIRE(client.generate(bounded, {}).result());
    REQUIRE(transport->timeouts.back() == std::chrono::milliseconds{90'000});

    transport->streams.push_back(testing::stream(200, {testing::sse("Привет"), std::string{testing::kDone}}));
    auto streamed = request();
    streamed.bound = cllm::GenerateBound{std::chrono::milliseconds{10'000}, 0, 32};
    std::vector<std::string> deltas;
    const auto result =
        client.generate_streaming(streamed, {}, [&deltas](std::string_view piece) { deltas.emplace_back(piece); })
            .result();
    REQUIRE(result);
    REQUIRE(transport->timeouts.back() == std::chrono::milliseconds{90'000});
    REQUIRE(transport->first_chunk_timeouts.back() == std::chrono::milliseconds{90'000});
}

TEST_CASE("llm: the documented deadlines and retries are the defaults", "[llm]") {
    const LlamaClientOptions defaults;
    REQUIRE(defaults.connect_timeout == std::chrono::milliseconds{2'000});
    REQUIRE(defaults.total_timeout == std::chrono::milliseconds{45'000});
    REQUIRE(defaults.retry_delays == std::array{std::chrono::milliseconds{250}, std::chrono::milliseconds{1'000}});
    REQUIRE(defaults.max_tokens == 1024);
}

TEST_CASE("llm: a valid completion becomes the plain reply and its token counts", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("Привет!"));
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE(result);
    CHECK(result->reply == "Привет!");
    CHECK(result->tool_calls.empty());
    CHECK(result->prompt_tokens == 7);
    CHECK(result->completion_tokens == 3);
}

TEST_CASE("llm: 500 is retried twice and then reported as unavailable", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(http::HttpResponse{500, R"({"error":{"code":500}})", {}});
    transport->replies.emplace_back(http::HttpResponse{500, R"({"error":{"code":500}})", {}});
    transport->replies.emplace_back(http::HttpResponse{500, R"({"error":{"code":500}})", {}});
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::llm_unavailable);
    CHECK(transport->calls.load() == 3);
}

TEST_CASE("llm: 429 is retried twice and then reported as rate limited", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    for (int i = 0; i < 3; ++i)
        transport->replies.emplace_back(http::HttpResponse{429, "", {}});
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::llm_rate_limited);
    CHECK(transport->calls.load() == 3);
}

TEST_CASE("llm: a 500 followed by a success stops retrying", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(http::HttpResponse{503, "", {}});
    transport->replies.emplace_back(ok("recovered"));
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE(result);
    CHECK(result->reply == "recovered");
    CHECK(transport->calls.load() == 2);
}

/* The transport's two codes are its own (`http_timeout`, `http_unavailable`); the client answers the LLM's, which is
   what Brain branches on. These two cases script the transport's and pin the mapping. */
TEST_CASE("llm: a timeout is reported at once and never retried", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(
        std::unexpected(core::Error(core::ErrorCode::http_timeout, "curl: timeout", trace())));
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::llm_timeout);
    CHECK(transport->calls.load() == 1);
}

TEST_CASE("llm: a connect failure is retried like a 5xx", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(
        std::unexpected(core::Error(core::ErrorCode::http_unavailable, "curl: reset", trace())));
    transport->replies.emplace_back(ok("second try"));
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE(result);
    CHECK(result->reply == "second try");
    CHECK(transport->calls.load() == 2);
    /* The retry sends the same request: the body is built once, before the loop. */
    REQUIRE(transport->bodies.size() == 2);
    CHECK(transport->bodies.at(0) == transport->bodies.at(1));
}

TEST_CASE("llm: a 400 is reported at once as an invalid response and never retried", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(http::HttpResponse{400, R"({"error":{"code":400}})", {}});
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(request(), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    CHECK(transport->calls.load() == 1);
}

/* The concurrency cap is the number of worker threads: a third request waits until one of two finishes. */
TEST_CASE("llm: the worker runs at most `concurrency` calls at once and the rest wait their turn", "[llm]") {
    class GateTransport final : public http::IHttpTransport {
    public:
        std::atomic<int> in_flight{0};
        std::atomic<int> peak{0};
        std::atomic<int> released{0};

        std::expected<http::HttpResponse, core::Error> post(http::HttpRequest) override {
            const auto now = ++in_flight;
            int expected = peak.load();
            while (now > expected && !peak.compare_exchange_weak(expected, now)) {
            }
            /* Hold the thread until the test has seen the peak, then answer. */
            while (released.load() == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            --in_flight;
            return http::HttpResponse{200, envelope("ok"), {}};
        }
    };
    auto transport = std::make_shared<GateTransport>();
    LlamaClient client(transport, options(), 2);
    std::vector<aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>> tasks;
    tasks.reserve(3);
    /* The process's first log, as in production (runtime.cpp logs on main before any pool work). Without it this
       is the one test whose first two log calls land on two pool workers at once, and ThreadSanitizer reports
       spdlog's registry singleton under construction while the other worker locks its mutex: the sanitizer presets
       instrument aw::tpl and aw::tobus (conan/profiles/gcc-15-tsan), but spdlog is a ConanCenter recipe and stays
       uninstrumented, so the magic static's __cxa_guard_release is invisible to TSan. */
    tel::Info("llm test: warm-up");
    for (int i = 0; i < 3; ++i)
        tasks.push_back(client.generate(request(), {}));
    /* Wait for the worker to fill — two inside the transport, the third queued — rather than for a fixed time a
       loaded runner can miss. The cap itself is asserted after the join: a third entry would leave the peak at 3. */
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (transport->in_flight.load() < 2 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    CHECK(transport->in_flight.load() == 2);
    transport->released.store(1);
    /* Joined without reading the values: this test asserts the cap through the transport. Waiting here is the one
       path ThreadSanitizer cannot verify on GCC: main blocks in Task::result() on libstdc++'s futex-based
       std::binary_semaphore, and TSan does not see the wake as a happens-before edge, so the cross-thread read of
       the result is reported as a race although finish() ran exactly once (DEVELOPMENT, Warnings and sanitizers).
       The nine single-task cases above take the same path and pass; three concurrent completions are what expose it. */
    for (auto& task : tasks) {
        TaskGroup group;
        co_spawn(group, std::move(task), [](std::exception_ptr) {});
        group.wait();
    }
    CHECK(transport->peak.load() == 2);
}

/* A stopped worker has no thread left to read its queue: accepting the job would suspend the coroutine for good,
   holding its frame and whatever the request owned until the process exits. It is failed instead, and stop() itself
   stays safe to call twice — the destructor is always the second caller. */
TEST_CASE("llm: a call made after the worker stopped fails instead of waiting forever", "[llm]") {
    http::HttpWorker worker(1);
    worker.stop();
    worker.stop();
    std::atomic<bool> ran{false};
    std::exception_ptr error;
    std::string what;
    TaskGroup group;
    /* The message is read on the pool thread the exception arrived on: the refcount that keeps the exception object
       alive lives in libstdc++, which the sanitizer does not instrument, so a rethrow on main after the pool released
       its last copy is reported as a race on the exception object (DEVELOPMENT, Warnings and sanitizers). */
    co_spawn(group, runs_on(&worker, &ran), [&error, &what](std::exception_ptr failure) {
        error = failure;
        try {
            std::rethrow_exception(failure);
        } catch (const std::exception& e) {
            what = e.what();
        }
    });
    group.wait();
    CHECK_FALSE(ran.load());
    REQUIRE(error != nullptr);
    CHECK(what.contains("stopped"));
}

/* The proposal's request: its own schema name and three bounded numbers, the caller's output reserve instead of the
   reply's, and no tools — a mood request is the schema and the burst, nothing else. */
TEST_CASE("llm: a mood request carries the mood schema and narrows the output reserve", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok(R"({"valence_delta": 0.1, "arousal_delta": 0.0, "energy_delta": 0.0})"));
    LlamaClient client(transport, options(), 1);
    auto mood = request();
    mood.response_schema = cllm::ResponseSchema::mood;
    mood.bound = cllm::GenerateBound{std::chrono::milliseconds{10'000}, 0, 64};
    auto result = client.generate(mood, {}).result();
    REQUIRE(result);
    /* A schema answer is text, never a reply: the two shapes do not mix. */
    CHECK(result->text == R"({"valence_delta": 0.1, "arousal_delta": 0.0, "energy_delta": 0.0})");
    CHECK(result->reply.empty());

    const auto body = nlohmann::json::parse(transport->bodies.front());
    REQUIRE(body.at("max_tokens") == 64);
    REQUIRE(body.at("response_format").at("type") == "json_schema");
    REQUIRE(body.at("response_format").at("json_schema").at("name") == "mood");
    const auto& schema = body.at("response_format").at("json_schema").at("schema");
    CHECK(schema.at("type") == "object");
    CHECK(schema.at("additionalProperties") == false);
    CHECK(schema.at("required") == nlohmann::json{"valence_delta", "arousal_delta", "energy_delta"});
    const auto component = nlohmann::json{{"type", "number"}, {"minimum", -1}, {"maximum", 1}};
    CHECK(schema.at("properties").at("valence_delta") == component);
    CHECK(schema.at("properties").at("arousal_delta") == component);
    CHECK(schema.at("properties").at("energy_delta") == component);
    /* No tools: the request body has the six completion keys and its own schema, nothing a tool loop would add. */
    CHECK(body.size() == 7);
}

/* The contact's proposal: its own schema name and two numbers in their own ranges — closeness only upward, trust both
   ways — with the caller's reserve and no tools, the mood request's shape exactly. */
TEST_CASE("llm: a standing request carries the attitude schema of two bounded numbers", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok(R"({"closeness_delta": 0.1, "trust_delta": -0.2})"));
    LlamaClient client(transport, options(), 1);
    auto standing = request();
    standing.response_schema = cllm::ResponseSchema::attitude;
    standing.bound = cllm::GenerateBound{std::chrono::milliseconds{10'000}, 0, 64};
    auto result = client.generate(standing, {}).result();
    REQUIRE(result);
    CHECK(result->text == R"({"closeness_delta": 0.1, "trust_delta": -0.2})");
    CHECK(result->reply.empty());

    const auto body = nlohmann::json::parse(transport->bodies.front());
    REQUIRE(body.at("max_tokens") == 64);
    REQUIRE(body.at("response_format").at("json_schema").at("name") == "attitude");
    const auto& schema = body.at("response_format").at("json_schema").at("schema");
    CHECK(schema.at("type") == "object");
    CHECK(schema.at("additionalProperties") == false);
    CHECK(schema.at("required") == nlohmann::json{"closeness_delta", "trust_delta"});
    /* Closeness is 0..1: it only rises, and the engine's own cap is what keeps one exchange small. */
    CHECK(schema.at("properties").at("closeness_delta") ==
          nlohmann::json{{"type", "number"}, {"minimum", 0}, {"maximum", 1}});
    CHECK(schema.at("properties").at("trust_delta") ==
          nlohmann::json{{"type", "number"}, {"minimum", -1}, {"maximum", 1}});
    CHECK(body.size() == 7);
}

/* The production shape in its native form: the server returns the call as content, the client recovers it as a
   call before the loop sees it. A request without tools keeps the same words as a reply. */
TEST_CASE("llm: invoke content is recovered as a call", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    const auto invoke = std::string{"<invoke name=\"find_tools\">\n"
                                    "<parameter name=\"intent\">Отправить фото</parameter>\n"
                                    "</invoke>"};
    transport->replies.emplace_back(ok(invoke));
    LlamaClient client(transport, options(), 1);
    auto with_tools = request();
    with_tools.tools.push_back(
        core::ToolSpec{"find_tools", "найти", R"({"type":"object","properties":{"intent":{"type":"string"}}})", ""});
    auto result = client.generate(with_tools, {}).result();
    REQUIRE(result);
    CHECK(result->reply.empty());
    REQUIRE(result->tool_calls.size() == 1);
    CHECK(result->tool_calls.front().name == "find_tools");
    CHECK(nlohmann::json::parse(result->tool_calls.front().arguments_json) ==
          nlohmann::json{{"intent", "Отправить фото"}});

    transport->replies.emplace_back(ok(invoke));
    auto plain = client.generate(request(), {}).result();
    REQUIRE(plain);
    CHECK(plain->tool_calls.empty());
    CHECK(plain->reply == invoke);
}

} // namespace aw::smlq_sfw::infra::llm
