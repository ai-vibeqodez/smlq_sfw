/** @file provider_caps_test.cpp Provider daily caps: the pre-attempt skip, the UTC day, accumulation and cost, the
    failed write, an exhausted list and the missing usage block */

#include "llm/llama_client.hpp"

#include "completion_fake.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/trace_id.hpp"
#include "log_capture.hpp"
#include "transport_fake.hpp"
#include "usage_memory_store.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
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
using testing::UsageMemoryStore;

class RecordingTelemetry final : public core::ITelemetry {
public:
    void llm_provider_request(std::string_view provider, core::ProviderStatus status) override {
        std::scoped_lock lock(mutex_);
        requests.emplace_back(provider, status);
    }
    void llm_provider_tokens(std::string_view provider, std::int64_t tokens) override {
        std::scoped_lock lock(mutex_);
        tokens_added.emplace_back(provider, tokens);
    }
    void llm_provider_skipped(std::string_view provider, core::ProviderSkipReason reason) override {
        std::scoped_lock lock(mutex_);
        skipped.emplace_back(provider, reason);
    }

    [[nodiscard]] std::vector<std::pair<std::string, core::ProviderStatus>> request_calls() const {
        std::scoped_lock lock(mutex_);
        return requests;
    }
    [[nodiscard]] std::vector<std::pair<std::string, std::int64_t>> token_calls() const {
        std::scoped_lock lock(mutex_);
        return tokens_added;
    }
    [[nodiscard]] std::vector<std::pair<std::string, core::ProviderSkipReason>> skip_calls() const {
        std::scoped_lock lock(mutex_);
        return skipped;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::pair<std::string, core::ProviderStatus>> requests;
    std::vector<std::pair<std::string, std::int64_t>> tokens_added;
    std::vector<std::pair<std::string, core::ProviderSkipReason>> skipped;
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

std::chrono::system_clock::time_point day(int year, int month, int date) {
    return std::chrono::system_clock::time_point{
        std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{static_cast<unsigned>(month)} /
                              std::chrono::day{static_cast<unsigned>(date)}}};
}

cllm::GenerateRequest request() {
    cllm::GenerateRequest out;
    out.trace_id = trace();
    out.messages = {{.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    return out;
}

cllm::EmbeddingRequest embedding_request() {
    return cllm::EmbeddingRequest{trace(), "hello"};
}

http::HttpResponse embedding_ok() {
    nlohmann::json body = {{"object", "list"},
                           {"data", nlohmann::json::array({{{"index", 0}, {"embedding", {0.5, 0.5}}}})},
                           {"usage", {{"prompt_tokens", 8}, {"total_tokens", 8}}}};
    return {200, body.dump(), {}};
}

std::size_t warns_containing(testing::LogCapture& capture, std::string_view what) {
    constexpr std::string_view prefix = "[warning] ";
    std::size_t count = 0;
    for (const auto& line : capture.lines()) {
        if (line.starts_with(prefix) && line.contains(what)) ++count;
    }
    return count;
}

/* The pre-attempt read reaches the cap, records `quota` and the skip, and the next provider answers; the successful
   call's tokens are still added to its own row. */
TEST_CASE("llm: a daily cap reached skips the provider and falls through", "[llm][provider][caps]") {
    testing::LogCapture capture;
    auto local = options();
    local.providers.front().daily_token_cap = 10;
    local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
    auto store = std::make_shared<UsageMemoryStore>();
    const auto today = day(2025, 12, 9);
    REQUIRE(store->add_provider_usage(trace(), "primary", "2025-12-09", core::ProviderUsage{10, 0, 0, 0}).result());
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("from fallback"));
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto clock = [today] { return today; };
    LlamaClient client(transport, std::move(local), 1, telemetry, store, clock);

    auto result = client.generate(request(), {}).result();
    REQUIRE(result);
    CHECK(result->reply == "from fallback");
    CHECK(transport->calls.load() == 1);
    CHECK(transport->urls.front() == "http://fallback:6969/v1/chat/completions");
    const auto requests = telemetry->request_calls();
    REQUIRE(requests.size() == 2);
    CHECK(requests.at(0) == std::pair{"primary", core::ProviderStatus::quota});
    CHECK(requests.at(1) == std::pair{"fallback", core::ProviderStatus::ok});
    const auto skipped = telemetry->skip_calls();
    REQUIRE(skipped.size() == 1);
    CHECK(skipped.front() == std::pair{"primary", core::ProviderSkipReason::daily_cap});
    const auto tokens = telemetry->token_calls();
    REQUIRE(tokens.size() == 1);
    CHECK(tokens.front() == std::pair{"fallback", std::int64_t{10}});
    CHECK(store->rows.at({"primary", "2025-12-09"}).prompt_tokens == 10);
    CHECK(store->rows.at({"fallback", "2025-12-09"}).prompt_tokens == 7);
    CHECK(store->rows.at({"fallback", "2025-12-09"}).completion_tokens == 3);
    CHECK(warns_containing(capture, "provider daily cap reached") == 1);
}

/* The same row is at the cap on one UTC date and fresh on the next, so the provider is asked again after midnight. */
TEST_CASE("llm: a provider's daily cap rolls over on the injected clock", "[llm][provider][caps]") {
    auto local = options();
    local.providers.front().daily_token_cap = 10;
    local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
    auto store = std::make_shared<UsageMemoryStore>();
    REQUIRE(store->add_provider_usage(trace(), "primary", "2025-12-09", core::ProviderUsage{10, 0, 0, 0}).result());
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("from fallback"));
    transport->replies.emplace_back(ok("from primary"));
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto now = day(2025, 12, 9);
    auto clock = [&now] { return now; };
    LlamaClient client(transport, std::move(local), 1, telemetry, store, clock);

    REQUIRE(client.generate(request(), {}).result());
    CHECK(transport->urls.front() == "http://fallback:6969/v1/chat/completions");
    now = day(2025, 12, 10);
    auto second = client.generate(request(), {}).result();
    REQUIRE(second);
    CHECK(second->reply == "from primary");
    REQUIRE(transport->urls.size() == 2);
    CHECK(transport->urls.at(1) == "http://primary:6969/v1/chat/completions");
    CHECK(store->rows.contains({"primary", "2025-12-10"}));
    const auto tokens = telemetry->token_calls();
    REQUIRE(tokens.size() == 2);
    CHECK(tokens.at(0) == std::pair{"fallback", std::int64_t{10}});
    CHECK(tokens.at(1) == std::pair{"primary", std::int64_t{10}});
}

/* The daily counters add across calls on one day, and the cost is integer micro-units from the configured rates. */
TEST_CASE("llm: provider usage accumulates and the cost is integer micro-units", "[llm][provider][caps]") {
    auto local = options();
    local.providers.front().input_cost_micros_per_mtok = 1'000'000;
    local.providers.front().output_cost_micros_per_mtok = 2'000'000;
    auto store = std::make_shared<UsageMemoryStore>();
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("one"));
    transport->replies.emplace_back(ok("two"));
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto clock = [] { return day(2025, 12, 9); };
    LlamaClient client(transport, std::move(local), 1, telemetry, store, clock);

    REQUIRE(client.generate(request(), {}).result());
    REQUIRE(client.generate(request(), {}).result());
    auto usage = store->provider_usage(trace(), "primary", "2025-12-09").result();
    REQUIRE(usage);
    REQUIRE(usage->has_value());
    /* Each reply reports 7 prompt and 3 completion tokens: 7 * 1 + 3 * 2 = 13 micros a call. */
    const auto stored = usage->value_or(core::ProviderUsage{});
    CHECK(stored.prompt_tokens == 14);
    CHECK(stored.completion_tokens == 6);
    CHECK(stored.embedding_tokens == 0);
    CHECK(stored.cost_micros == 26);
    const auto tokens = telemetry->token_calls();
    REQUIRE(tokens.size() == 2);
    CHECK(tokens.at(0) == std::pair{"primary", std::int64_t{10}});
    CHECK(tokens.at(1) == std::pair{"primary", std::int64_t{10}});
}

TEST_CASE("llm: an embedding call adds its reported embedding tokens and input cost", "[llm][provider][caps]") {
    auto local = options();
    local.embedding_providers.front().input_cost_micros_per_mtok = 500'000;
    local.embedding_providers.front().output_cost_micros_per_mtok = 9'000'000; /* never applied to an embedding */
    auto store = std::make_shared<UsageMemoryStore>();
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(embedding_ok());
    auto telemetry = std::make_shared<RecordingTelemetry>();
    LlamaClient client(transport, std::move(local), 1, telemetry, store, [] { return day(2025, 12, 9); });

    REQUIRE(client.embed(embedding_request()).result());
    auto usage = store->provider_usage(trace(), "embed-primary", "2025-12-09").result();
    REQUIRE(usage);
    REQUIRE(usage->has_value());
    const auto stored = usage->value_or(core::ProviderUsage{});
    CHECK(stored.prompt_tokens == 0);
    CHECK(stored.completion_tokens == 0);
    CHECK(stored.embedding_tokens == 8);
    CHECK(stored.cost_micros == 4);
    const auto tokens = telemetry->token_calls();
    REQUIRE(tokens.size() == 1);
    CHECK(tokens.front() == std::pair{"embed-primary", std::int64_t{8}});
}

/* A store refusal on the write is one Warn and the reply is still the successful call's. */
TEST_CASE("llm: a failed usage write never fails the successful reply", "[llm][provider][caps]") {
    testing::LogCapture capture;
    auto local = options();
    auto store = std::make_shared<UsageMemoryStore>();
    store->fail_write = true;
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok("still delivered"));
    LlamaClient client(transport, std::move(local), 1, {}, store, [] { return day(2025, 12, 9); });

    auto result = client.generate(request(), {}).result();
    REQUIRE(result);
    CHECK(result->reply == "still delivered");
    CHECK(store->rows.empty());
    CHECK(store->writes == 1);
    CHECK(warns_containing(capture, "provider usage not stored") == 1);
}

TEST_CASE("llm: every provider over its cap fails with the existing unavailable error", "[llm][provider][caps]") {
    auto local = options();
    /* A zero token cap is already reached before the first row exists; the fallback has a cost cap. */
    local.providers.front().daily_token_cap = 0;
    local.providers.push_back(provider("fallback", "http://fallback:6969", "fallback-model"));
    local.providers.back().daily_cost_micros = 1;
    auto store = std::make_shared<UsageMemoryStore>();
    REQUIRE(store->add_provider_usage(trace(), "fallback", "2025-12-09", core::ProviderUsage{0, 0, 0, 1}).result());
    auto transport = std::make_shared<testing::ScriptedTransport>();
    auto telemetry = std::make_shared<RecordingTelemetry>();
    LlamaClient client(transport, std::move(local), 1, telemetry, store, [] { return day(2025, 12, 9); });

    auto result = client.generate(request(), {}).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_unavailable);
    CHECK(transport->calls.load() == 0);
    const auto requests = telemetry->request_calls();
    REQUIRE(requests.size() == 2);
    CHECK(requests.at(0) == std::pair{"primary", core::ProviderStatus::quota});
    CHECK(requests.at(1) == std::pair{"fallback", core::ProviderStatus::quota});
    CHECK(telemetry->skip_calls().size() == 2);
    CHECK(telemetry->token_calls().empty());
}

/* An envelope with no usage block still answers; the call is charged zero tokens and the missing block is one Warn. */
TEST_CASE("llm: a response without a usage block counts zero and logs one Warn", "[llm][provider][caps]") {
    testing::LogCapture capture;
    auto local = options();
    auto store = std::make_shared<UsageMemoryStore>();
    nlohmann::json body = nlohmann::json::parse(testing::envelope("no usage block"));
    body.erase("usage");
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(http::HttpResponse{200, body.dump(), {}});
    auto telemetry = std::make_shared<RecordingTelemetry>();
    LlamaClient client(transport, std::move(local), 1, telemetry, store, [] { return day(2025, 12, 9); });

    auto result = client.generate(request(), {}).result();
    REQUIRE(result);
    CHECK(result->reply == "no usage block");
    CHECK(result->usage_reported == false);
    auto usage = store->provider_usage(trace(), "primary", "2025-12-09").result();
    REQUIRE(usage);
    REQUIRE(usage->has_value());
    const auto stored = usage->value_or(core::ProviderUsage{});
    CHECK(stored.prompt_tokens == 0);
    CHECK(stored.completion_tokens == 0);
    CHECK(stored.cost_micros == 0);
    const auto tokens = telemetry->token_calls();
    REQUIRE(tokens.size() == 1);
    CHECK(tokens.front() == std::pair{"primary", std::int64_t{0}});
    CHECK(warns_containing(capture, "provider response has no usage") == 1);
}

/* A stream's accounting chunk carries the usage block too: the reply is text as before and the provider row is
   charged the reported counts. */
TEST_CASE("llm: a streamed reply's accounting chunk is added to the provider's day", "[llm][provider][caps]") {
    auto local = options();
    auto store = std::make_shared<UsageMemoryStore>();
    const nlohmann::json accounting = {
        {"choices", nlohmann::json::array()},
        {"usage", {{"prompt_tokens", 5}, {"completion_tokens", 6}, {"total_tokens", 11}}}};
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->streams.push_back(
        stream(200, {sse("hello"), "data: " + accounting.dump() + "\n\n", std::string{kDone}}));
    auto telemetry = std::make_shared<RecordingTelemetry>();
    LlamaClient client(transport, std::move(local), 1, telemetry, store, [] { return day(2025, 12, 9); });

    std::vector<std::string> deltas;
    auto result =
        client.generate_streaming(request(), {}, [&deltas](std::string_view piece) { deltas.emplace_back(piece); })
            .result();
    REQUIRE(result);
    CHECK(*result == "hello");
    CHECK(deltas == std::vector<std::string>{"hello"});
    auto usage = store->provider_usage(trace(), "primary", "2025-12-09").result();
    REQUIRE(usage);
    REQUIRE(usage->has_value());
    const auto stored = usage->value_or(core::ProviderUsage{});
    CHECK(stored.prompt_tokens == 5);
    CHECK(stored.completion_tokens == 6);
    const auto tokens = telemetry->token_calls();
    REQUIRE(tokens.size() == 1);
    CHECK(tokens.front() == std::pair{"primary", std::int64_t{11}});
}

} // namespace
} // namespace aw::smlq_sfw::infra::llm
