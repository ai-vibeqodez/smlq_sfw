/** @file provider_test.cpp the ordered provider list: every fallthrough trigger, a terminal status, the exhausted
    list, the provider labels and the Authorization handover */

#include "llm/llama_client.hpp"

#include "completion_fake.hpp"
#include "core/trace_id.hpp"
#include "log_capture.hpp"
#include "transport_fake.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cllm = aw::smlq_sfw::core::llm;
namespace aw::smlq_sfw::infra::llm {
namespace {

using testing::kDone;
using testing::ok;
using testing::sse;
using testing::stream;
using testing::trace;

class RecordingTelemetry final : public core::ITelemetry {
public:
    void llm_provider_request(std::string_view provider, core::ProviderStatus status) override {
        std::scoped_lock lock(mutex_);
        calls.emplace_back(provider, status);
    }

    [[nodiscard]] std::vector<std::pair<std::string, core::ProviderStatus>> recorded() const {
        std::scoped_lock lock(mutex_);
        return calls;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::pair<std::string, core::ProviderStatus>> calls;
};

ProviderOptions provider(std::string name, std::string endpoint, std::string model,
                         std::optional<std::int32_t> dimension = std::nullopt) {
    ProviderOptions out;
    out.name = std::move(name);
    out.endpoint = std::move(endpoint);
    out.model = std::move(model);
    out.dimension = dimension;
    return out;
}

LlamaClientOptions options() {
    LlamaClientOptions out;
    out.providers.push_back(provider("primary", "http://primary:6969", "gemma-test"));
    out.embedding_providers.push_back(provider("embed-primary", "http://embed-primary:6969", "nomic-test", 2));
    out.retry_delays = {std::chrono::milliseconds{1}, std::chrono::milliseconds{1}};
    return out;
}

std::vector<double> values(std::size_t dimension) {
    std::vector<double> out(dimension, 0.5);
    return out;
}

http::HttpResponse embedding_ok(std::size_t dimension) {
    nlohmann::json body = {{"object", "list"},
                           {"data", nlohmann::json::array({{{"index", 0}, {"embedding", values(dimension)}}})}};
    return {200, body.dump(), {}};
}

cllm::EmbeddingRequest embedding_request() {
    return cllm::EmbeddingRequest{core::SequentialTraceIdSource::for_index(1), "hello"};
}

std::string provider_line(const std::vector<std::string>& lines, std::string_view needle) {
    for (const auto& line : lines) {
        if (line.contains(needle)) return line;
    }
    return {};
}

} // namespace

/* Each trigger is one attempt of the embedding type, followed by the next provider's success. The shared loop records
   the failed provider as `fallthrough` and the answering provider as `ok`, and never asks the second provider after a
   terminal status. */
TEST_CASE("llm: every retryable failure falls through in order", "[llm][provider]") {
    for (const auto status : {402, 408, 429, 500}) {
        INFO(status);
        auto local = options();
        local.embedding_providers.push_back(
            provider("embed-fallback", "http://embed-fallback:6969", "nomic-fallback", 2));
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(http::HttpResponse{status, R"({"error":{"message":"no"}})", {}});
        transport->replies.emplace_back(embedding_ok(2));
        auto telemetry = std::make_shared<RecordingTelemetry>();
        LlamaClient client(transport, std::move(local), 1, telemetry);

        auto result = client.embed(embedding_request()).result();
        REQUIRE(result);
        CHECK(result->model == "nomic-fallback");
        CHECK(transport->calls.load() == 2);
        CHECK(transport->urls.front() == "http://embed-primary:6969/v1/embeddings");
        CHECK(transport->urls.back() == "http://embed-fallback:6969/v1/embeddings");
        const auto recorded = telemetry->recorded();
        REQUIRE(recorded.size() == 2);
        CHECK(recorded.at(0) == std::pair{"embed-primary", core::ProviderStatus::fallthrough});
        CHECK(recorded.at(1) == std::pair{"embed-fallback", core::ProviderStatus::ok});
    }
}

TEST_CASE("llm: a timeout and a connect failure fall through without a retry", "[llm][provider]") {
    for (const auto code : {core::ErrorCode::http_timeout, core::ErrorCode::http_unavailable}) {
        INFO(static_cast<int>(code));
        auto local = options();
        local.embedding_providers.push_back(
            provider("embed-fallback", "http://embed-fallback:6969", "nomic-fallback", 2));
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(std::unexpected(core::Error{code, "transport", trace()}));
        transport->replies.emplace_back(embedding_ok(2));
        LlamaClient client(transport, std::move(local), 1);

        auto result = client.embed(embedding_request()).result();
        REQUIRE(result);
        CHECK(transport->calls.load() == 2);
        CHECK(result->model == "nomic-fallback");
    }
}

/* 400, 401 and 403 are the caller's configuration or credential, not another provider's turn: one Error names the
   provider, the second provider is never asked, and the key never appears in the message. */
TEST_CASE("llm: 400, 401 and 403 are terminal and name the provider, never its key", "[llm][provider]") {
    for (const auto status : {400, 401, 403}) {
        INFO(status);
        auto local = options();
        local.providers.front().api_key = platform::SecretString{std::string_view{"top-secret-key"}};
        local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(http::HttpResponse{status, R"({"error":{"message":"no"}})", {}});
        auto telemetry = std::make_shared<RecordingTelemetry>();
        LlamaClient client(transport, std::move(local), 1, telemetry);

        cllm::GenerateRequest request;
        request.trace_id = trace();
        request.messages = {{.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
        auto result = client.generate(request, {}).result();
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
        CHECK(result.error().message.contains("primary"));
        CHECK(!result.error().message.contains("top-secret-key"));
        CHECK(transport->calls.load() == 1);
        const auto recorded = telemetry->recorded();
        REQUIRE(recorded.size() == 1);
        CHECK(recorded.front() == std::pair{"primary", core::ProviderStatus::error});
    }
}

TEST_CASE("llm: every provider exhausted fails with the last existing code", "[llm][provider]") {
    auto local = options();
    local.embedding_providers.push_back(provider("embed-fallback", "http://embed-fallback:6969", "nomic-fallback", 2));
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(http::HttpResponse{500, "", {}});
    transport->replies.emplace_back(http::HttpResponse{503, "", {}});
    auto telemetry = std::make_shared<RecordingTelemetry>();
    LlamaClient client(transport, std::move(local), 1, telemetry);

    auto result = client.embed(embedding_request()).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_unavailable);
    CHECK(transport->calls.load() == 2);
    const auto recorded = telemetry->recorded();
    REQUIRE(recorded.size() == 2);
    CHECK(recorded.at(0) == std::pair{"embed-primary", core::ProviderStatus::fallthrough});
    CHECK(recorded.at(1) == std::pair{"embed-fallback", core::ProviderStatus::error});
}

TEST_CASE("llm: a provider's dimension pins that provider's answer", "[llm][provider]") {
    auto local = options();
    local.embedding_providers.push_back(provider("embed-fallback", "http://embed-fallback:6969", "nomic-fallback", 3));
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(http::HttpResponse{429, "", {}});
    transport->replies.emplace_back(embedding_ok(2));
    LlamaClient client(transport, std::move(local), 1);

    auto result = client.embed(embedding_request()).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::embedding_dimension_mismatch);
    CHECK(result.error().message.contains("embed-fallback"));
    CHECK(transport->calls.load() == 2);
}

/* The chat's own retry policy runs before the provider list moves on; a terminal 400 stays on the first provider. The
   log names the resolved provider and its trace, and a key in the first provider's header never appears in a line. */
TEST_CASE("llm: chat retries its provider before falling through, and the log carries the provider name",
          "[llm][provider]") {
    testing::LogCapture capture;
    auto local = options();
    local.providers.front().api_key = platform::SecretString{std::string_view{"chat-secret"}};
    local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
    auto transport = std::make_shared<testing::ScriptedTransport>();
    for (int i = 0; i < 3; ++i)
        transport->replies.emplace_back(http::HttpResponse{500, "", {}});
    transport->replies.emplace_back(ok("from fallback"));
    auto telemetry = std::make_shared<RecordingTelemetry>();
    LlamaClient client(transport, std::move(local), 1, telemetry);

    cllm::GenerateRequest request;
    request.trace_id = trace();
    request.messages = {{.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    auto result = client.generate(request, {}).result();
    REQUIRE(result);
    CHECK(result->reply == "from fallback");
    CHECK(transport->calls.load() == 4);
    CHECK(transport->headers.at(0) == std::vector<std::string>{"Authorization: Bearer chat-secret"});
    const auto recorded = telemetry->recorded();
    REQUIRE(recorded.size() == 2);
    CHECK(recorded.at(0) == std::pair{"primary", core::ProviderStatus::fallthrough});
    CHECK(recorded.at(1) == std::pair{"fallback", core::ProviderStatus::ok});
    const auto lines = capture.lines();
    CHECK(!provider_line(lines, "provider fallthrough").empty());
    CHECK(!provider_line(lines, "from='primary' to='fallback'").empty());
    const auto completion = provider_line(lines, "provider='fallback'");
    CHECK(!completion.empty());
    CHECK(completion.contains("trace_id=" + request.trace_id));
    for (const auto& line : lines)
        CHECK(!line.contains("chat-secret"));
}

/* A stream has no retry, but an earlier provider that never wrote a text can still be left behind. After the first
   delta the caller has seen words that cannot be taken back, so the next provider is never asked. */
TEST_CASE("llm: a stream falls through only before its first text", "[llm][provider]") {
    auto request = [&] {
        cllm::GenerateRequest out;
        out.trace_id = trace();
        out.messages = {{.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
        return out;
    };
    {
        auto local = options();
        local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->streams.push_back(stream(503, {}));
        transport->streams.push_back(stream(200, {sse("ok"), std::string{kDone}}));
        auto telemetry = std::make_shared<RecordingTelemetry>();
        LlamaClient client(transport, std::move(local), 1, telemetry);
        std::vector<std::string> deltas;
        auto result =
            client.generate_streaming(request(), {}, [&deltas](std::string_view piece) { deltas.emplace_back(piece); })
                .result();
        REQUIRE(result);
        CHECK(*result == "ok");
        CHECK(deltas == std::vector<std::string>{"ok"});
        CHECK(transport->calls.load() == 2);
        const auto recorded = telemetry->recorded();
        REQUIRE(recorded.size() == 2);
        CHECK(recorded.at(0) == std::pair{"primary", core::ProviderStatus::fallthrough});
        CHECK(recorded.at(1) == std::pair{"fallback", core::ProviderStatus::ok});
    }
    {
        auto local = options();
        local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->streams.push_back(
            stream({sse("partial")}, core::Error{core::ErrorCode::http_unavailable, "reset", trace()}));
        transport->streams.push_back(stream(200, {sse("ok"), std::string{kDone}}));
        auto telemetry = std::make_shared<RecordingTelemetry>();
        LlamaClient client(transport, std::move(local), 1, telemetry);
        std::vector<std::string> deltas;
        auto result =
            client.generate_streaming(request(), {}, [&deltas](std::string_view piece) { deltas.emplace_back(piece); })
                .result();
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_timeout);
        CHECK(deltas == std::vector<std::string>{"partial"});
        CHECK(transport->calls.load() == 1);
        const auto recorded = telemetry->recorded();
        REQUIRE(recorded.size() == 1);
        CHECK(recorded.front() == std::pair{"primary", core::ProviderStatus::error});
    }
}

TEST_CASE("llm: an empty api_key omits Authorization", "[llm][provider]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("plain"));
    LlamaClient client(transport, options(), 1);
    cllm::GenerateRequest request;
    request.trace_id = trace();
    request.messages = {{.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    REQUIRE(client.generate(request, {}).result());
    REQUIRE(transport->headers.size() == 1);
    CHECK(transport->headers.front().empty());
}

TEST_CASE("llm: no provider configured is the existing unavailable error", "[llm][provider]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, LlamaClientOptions{}, 1);
    auto result = client.embed(embedding_request()).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_unavailable);
    CHECK(transport->calls.load() == 0);
}

} // namespace aw::smlq_sfw::infra::llm
