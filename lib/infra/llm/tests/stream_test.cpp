/** @file stream_test.cpp the streamed reply through a scripted transport: the request and its three deadlines, a
    body cut anywhere and assembled delta by delta, the sentinel, the cut turn, the code each failure maps to, the
    bound held while the text streams, cancellation between chunks, and no log line carrying the text */

#include "llm/llama_client.hpp"

#include "completion_fake.hpp"
#include "core/trace_id.hpp"
#include "log_capture.hpp"
#include "transport_fake.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <stdexcept>
#include <tuple>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cllm = aw::smlq_sfw::core::llm;
namespace aw::smlq_sfw::infra::llm {
namespace {

using testing::kDone;
using testing::sse;
using testing::stream;
using testing::trace;

LlamaClientOptions options() {
    LlamaClientOptions o;
    o.providers.push_back(ProviderOptions{"local", "http://llama-server-cpu:6969", {}, "gemma-test", std::nullopt});
    o.retry_delays = {std::chrono::milliseconds{1}, std::chrono::milliseconds{1}};
    return o;
}

cllm::GenerateRequest request() {
    cllm::GenerateRequest r;
    r.trace_id = trace();
    r.messages = {{.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    return r;
}

/* One call, every delta collected in the order it arrived on the worker thread — read after `result()` returned. */
std::expected<std::string, core::Error> run_stream(LlamaClient& client, std::vector<std::string>& deltas,
                                                   cllm::GenerateRequest req = request()) {
    return client
        .generate_streaming(std::move(req), {}, [&deltas](std::string_view piece) { deltas.emplace_back(piece); })
        .result();
}

/* The same event as a server that ends lines with CRLF writes it. */
std::string crlf(std::string event) {
    for (auto at = event.find('\n'); at != std::string::npos; at = event.find('\n', at + 2))
        event.replace(at, 1, "\r\n");
    return event;
}

} // namespace

/* Pins the numbers docs/LLM.md § Streaming states — "the first chunk within 30 s, then 20 s of silence is a timeout
   and 120 s in total" — and the body's one switch, `"stream": true`, beside the fields a buffered request carries. */
TEST_CASE("llm: a streamed request carries stream true and the three deadlines of a stream", "[llm][stream]") {
    const LlamaClientOptions defaults;
    REQUIRE(defaults.stream_first_chunk_timeout == std::chrono::milliseconds{30'000});
    REQUIRE(defaults.stream_idle_timeout == std::chrono::milliseconds{20'000});
    REQUIRE(defaults.stream_total_timeout == std::chrono::milliseconds{120'000});

    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {sse("Привет!"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const auto result = run_stream(client, deltas);
    REQUIRE(result);
    CHECK(*result == "Привет!");
    CHECK(deltas == std::vector<std::string>{"Привет!"});
    REQUIRE(transport->calls.load() == 1);
    CHECK(transport->urls.front() == "http://llama-server-cpu:6969/v1/chat/completions");
    const auto body = nlohmann::json::parse(transport->bodies.front());
    CHECK(body.at("stream") == true);
    CHECK(body.at("model") == "gemma-test");
    CHECK(body.at("max_tokens") == 1024);
    CHECK_FALSE(body.contains("response_format"));
    CHECK(transport->timeouts.front() == std::chrono::milliseconds{120'000});
    CHECK(transport->first_chunk_timeouts.front() == std::chrono::milliseconds{30'000});
    CHECK(transport->idle_timeouts.front() == std::chrono::milliseconds{20'000});
}

TEST_CASE("llm: a request's bound narrows a stream's total deadline and never widens it", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {sse("ок"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    auto req = request();
    req.bound = cllm::GenerateBound{.timeout = std::chrono::milliseconds{10'000}, .retries = 2, .max_tokens = 64};
    SECTION("a shorter bound and a smaller reserve are the request's") {
        REQUIRE(run_stream(client, deltas, req));
        CHECK(transport->timeouts.front() == std::chrono::milliseconds{10'000});
        CHECK(nlohmann::json::parse(transport->bodies.front()).at("max_tokens") == 64);
    }
    SECTION("a longer bound keeps the stream's own deadline") {
        req.bound->timeout = std::chrono::milliseconds{300'000};
        REQUIRE(run_stream(client, deltas, req));
        CHECK(transport->timeouts.front() == std::chrono::milliseconds{120'000});
    }
}

/* The body as a socket delivers it rather than as a server wrote it: a line in three reads, a UTF-8 sequence split
   across two of them, a CR that ends one read with its LF starting the next, a CRLF event, and the comment a server
   sends to keep an idle connection warm. Each chunk's text is one delta, in order. */
TEST_CASE("llm: a fragmented stream is assembled into the reply, delta by delta", "[llm][stream]") {
    const auto first = sse("При");
    const auto split = first.find("р"); /* the first byte of the two that make the letter */
    REQUIRE(split != std::string::npos);
    const auto second = crlf(sse("вет!"));
    const auto carriage = second.rfind('\r');
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {": keep-alive\n\n", first.substr(0, 7), /* "data: {" */
                                              first.substr(7, split + 1 - 7),         /* … and half a letter */
                                              first.substr(split + 1),                /* the letter's other half */
                                              second.substr(0, carriage + 1),         /* … through the CR */
                                              second.substr(carriage + 1),            /* the LF, then the blank line */
                                              sse("", "stop"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const auto result = run_stream(client, deltas);
    REQUIRE(result);
    CHECK(*result == "Привет!");
    CHECK(deltas == std::vector<std::string>{"При", "вет!"});
}

TEST_CASE("llm: a stream that ends with no text is an invalid response", "[llm][stream]") {
    std::vector<std::string> deltas;
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, options(), 1);
    SECTION("the sentinel alone") {
        transport->streams.push_back(stream(200, {std::string{kDone}}));
    }
    SECTION("a chunk that carries only the role and the end") {
        transport->streams.push_back(stream(200, {sse(""), sse("", "stop"), std::string{kDone}}));
    }
    SECTION("a chunk that is not JSON") {
        transport->streams.push_back(stream(200, {"data: not a completion\n\n", std::string{kDone}}));
    }
    const auto result = run_stream(client, deltas);
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    CHECK(result.error().trace_id == trace());
    CHECK(deltas.empty());
}

/* The server says so itself when max_tokens ended the turn, and the text before it was still the caller's. */
TEST_CASE("llm: a reply cut by max_tokens reports finish_reason length as an invalid response", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {sse("Привет"), sse("", "length"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const auto result = run_stream(client, deltas);
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    CHECK(result.error().message.contains("max_tokens"));
    CHECK(deltas == std::vector<std::string>{"Привет"});
}

/* An error status is no stream: classified exactly as a buffered answer's, and nothing of its body reaches the
   caller even when it is shaped like events. */
TEST_CASE("llm: an error status is classified as a buffered answer's and none of it is streamed", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    SECTION("429 is the rate limit") {
        transport->streams.push_back(stream(429, {sse("не текст")}));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_rate_limited);
    }
    SECTION("503 is unavailable") {
        transport->streams.push_back(stream(503, {}));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_unavailable);
    }
    SECTION("400 is an invalid response") {
        transport->streams.push_back(stream(400, {}));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    }
    CHECK(deltas.empty());
}

/* The stream's vocabulary (docs/LLM.md § Streaming): a deadline is its own code, whoever it caught; a stream that
   broke before any text is the server being away, and one that broke after it began is a reply that never finished. */
TEST_CASE("llm: a stream's deadline is llm_stream_timeout and it is never retried", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const core::Error deadline{core::ErrorCode::http_timeout, "curl: no first chunk within 30000 ms", trace()};
    SECTION("before the first chunk") {
        transport->streams.push_back(stream({}, deadline));
    }
    SECTION("after text began") {
        transport->streams.push_back(stream({sse("Привет")}, deadline));
        transport->streams.push_back(stream(200, {sse("Привет"), std::string{kDone}}));
    }
    const auto result = run_stream(client, deltas);
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_stream_timeout);
    CHECK(result.error().trace_id == trace());
    /* One attempt, though a second scripted stream was there to be taken: the text cannot be delivered twice. */
    CHECK(transport->calls.load() == 1);
}

TEST_CASE("llm: a stream that fails before its first delta is unavailable and after it a timeout", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const core::Error dropped{core::ErrorCode::http_unavailable, "curl: connection reset", trace()};
    SECTION("no answer at all") {
        transport->streams.push_back(stream({}, dropped));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_unavailable);
        CHECK(deltas.empty());
    }
    SECTION("a body that closed before the sentinel, with no text") {
        transport->streams.push_back(stream(200, {": keep-alive\n\n"}));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_unavailable);
        CHECK(deltas.empty());
    }
    SECTION("the connection dropped after text began") {
        transport->streams.push_back(stream({sse("При"), sse("вет")}, dropped));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_timeout);
        CHECK(deltas == std::vector<std::string>{"При", "вет"});
    }
    SECTION("a body that closed before the sentinel, after text began") {
        transport->streams.push_back(stream(200, {sse("При")}));
        const auto result = run_stream(client, deltas);
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_timeout);
        CHECK(deltas == std::vector<std::string>{"При"});
    }
}

/* The reply's bound is held while the text streams, not only at its end: a caller that sends what it receives never
   receives a piece past 4,096 code points. Pins docs/LLM.md § What a turn is accepted as, "at most 4,096 code
   points", for a stream. */
TEST_CASE("llm: a reply past 4096 code points is stopped at the bound and the last piece never reaches the caller",
          "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {sse(std::string(4096, 'x')), sse("y"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const auto result = run_stream(client, deltas);
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    CHECK(result.error().message == "reply is over 4096 characters");
    REQUIRE(deltas.size() == 1);
    CHECK(deltas.front().size() == 4096);
}

/* The ceiling a buffered answer has is the stream's too, held while the bytes arrive: no piece past 1 MiB is taken
   and no event of it is read. Pins docs/LLM.md § The transport, "the response body is capped at 1 MiB". */
TEST_CASE("llm: a stream past the 1 MiB body ceiling is refused and never read to its end", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(
        stream(200, {sse("начало"), std::string(http::kMaxResponseBodyBytes, ':'), ":\n\n", std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    const auto result = run_stream(client, deltas);
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    CHECK(result.error().message == "the stream is over 1 MiB");
    CHECK(deltas == std::vector<std::string>{"начало"});
}

/* Cancellation is checked between two chunks and never inside one: the chunk the caller was handed is complete, and
   the one after it is not handed over. The check holds inside a single read, where several events arrive at once.
   Asserted by hand rather than through REQUIRE_THROWS_AS: `std::rethrow_exception` is `[[noreturn]]`, so the
   statement a Catch2 macro expands after the call is unreachable code (MSVC C4702, an error under /WX). */
TEST_CASE("llm: cancellation between chunks ends the stream with OperationCanceledException", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {sse("первый"), sse("второй"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    aw::tpl::threading::CancellationTokenSource cancel;
    std::vector<std::string> deltas;
    bool cancelled = false;
    try {
        std::ignore = client
                          .generate_streaming(request(), cancel.token(),
                                              [&](std::string_view piece) {
                                                  deltas.emplace_back(piece);
                                                  cancel.cancel();
                                              })
                          .result();
    } catch (const aw::tpl::OperationCanceledException&) {
        cancelled = true;
    }
    REQUIRE(cancelled);
    CHECK(deltas == std::vector<std::string>{"первый"});
}

/* The callback runs where an exception must not escape — libcurl's C write callback — so its own throw is carried
   back and rethrown to the caller once the call has ended, instead of ending the process. */
TEST_CASE("llm: a delta callback that throws has its exception rethrown to the caller", "[llm][stream]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(stream(200, {sse("Привет"), std::string{kDone}}));
    LlamaClient client(transport, options(), 1);
    std::string what;
    try {
        std::ignore =
            client.generate_streaming(request(), {}, [](std::string_view) { throw std::runtime_error("boom"); })
                .result();
    } catch (const std::exception& e) {
        what = e.what();
    }
    CHECK(what == "boom");
}

/* Pins docs/LLM.md § What the client logs, "never the content": a complete stream and a failed one, both at Debug
   and below, and no line carries the reply's text or a piece of it. */
TEST_CASE("llm: no log line carries the streamed reply or a piece of it", "[llm][stream]") {
    testing::LogCapture capture;
    const std::string secret = "SECRETSTREAMTEXT";
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, options(), 1);
    std::vector<std::string> deltas;
    transport->streams.push_back(stream(200, {sse(secret), sse("", "stop"), std::string{kDone}}));
    REQUIRE(run_stream(client, deltas));
    const core::Error dropped{core::ErrorCode::http_unavailable, "curl: connection reset", trace()};
    transport->streams.push_back(stream({sse(secret)}, dropped));
    REQUIRE(!run_stream(client, deltas));
    const auto lines = capture.lines();
    REQUIRE(!lines.empty());
    for (const auto& line : lines)
        CHECK(!line.contains(secret));
}

} // namespace aw::smlq_sfw::infra::llm
