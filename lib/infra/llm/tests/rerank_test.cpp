/** @file rerank_test.cpp /rerank: the request shape, the one finite score per text, the deadline and the no-retry rule */

#include "llm/llama_client.hpp"

#include "core/trace_id.hpp"
#include "transport_fake.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cllm = aw::smlq_sfw::core::llm;
namespace aw::smlq_sfw::infra::llm {
namespace {

LlamaClientOptions options() {
    LlamaClientOptions o;
    o.endpoint = "http://llama-server-cpu:6969";
    o.rerank_endpoint = "http://llama-rerank-cpu:6969";
    o.rerank_model = "bge-reranker-test";
    return o;
}

http::HttpResponse rerank_ok(std::vector<std::pair<int, double>> results) {
    nlohmann::json items = nlohmann::json::array();
    for (const auto& [index, score] : results)
        items.push_back(nlohmann::json{{"index", index}, {"relevance_score", score}});
    return {200, nlohmann::json{{"model", "bge-reranker-test"}, {"results", items}}.dump(), {}};
}

cllm::RerankRequest request(std::vector<std::string> texts = {"first", "second", "third"}) {
    return cllm::RerankRequest{core::SequentialTraceIdSource::for_index(1), "the query", std::move(texts)};
}

} // namespace

/* The pinned llama.cpp Jina shape: the configured model, the query and the candidate texts, over `/rerank`; the
   response's scores are mapped back to input order even though the server's results are sorted by score. */
TEST_CASE("llm: a rerank request names the model, query and documents and answers input order", "[llm][rerank]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(rerank_ok({{0, 0.2}, {1, 0.9}, {2, 0.4}}));
    LlamaClient client(transport, options(), 1);
    auto result = client.rerank(request()).result();
    REQUIRE(result);
    CHECK(*result == std::vector<float>{0.2F, 0.9F, 0.4F});
    REQUIRE(transport->calls.load() == 1);
    REQUIRE(transport->urls.front() == "http://llama-rerank-cpu:6969/rerank");
    REQUIRE(transport->timeouts.front() == std::chrono::milliseconds{10'000});
    const auto body = nlohmann::json::parse(transport->bodies.front());
    REQUIRE(body.size() == 3);
    REQUIRE(body.at("model") == "bge-reranker-test");
    REQUIRE(body.at("query") == "the query");
    REQUIRE(body.at("documents") == nlohmann::json{"first", "second", "third"});
}

/* The adapter's own defaults are the documented ones: 2 s connect and 10 s total, and one attempt. */
TEST_CASE("llm: the rerank defaults are the documented ones", "[llm][rerank]") {
    const LlamaClientOptions defaults;
    REQUIRE(defaults.rerank_connect_timeout == std::chrono::milliseconds{2'000});
    REQUIRE(defaults.rerank_total_timeout == std::chrono::milliseconds{10'000});
}

/* Exactly one finite score per text is the answer's contract: a missing, extra, duplicate, non-finite or wrongly
   shaped score is llm_invalid_response, never a shorter or longer vector. */
TEST_CASE("llm: a rerank answer without one finite score per text is refused", "[llm][rerank]") {
    const std::vector<std::string> bodies{
        "not json",
        "[]",
        R"({"results":"no"})",
        R"({"results":[{"index":0,"relevance_score":0.2}]})",
        R"({"results":[{"index":0,"relevance_score":0.2},{"index":0,"relevance_score":0.4}]})",
        R"({"results":[{"index":0,"relevance_score":0.2},{"index":2,"relevance_score":0.4}]})",
        R"({"results":[{"index":0},{"index":1,"relevance_score":0.4}]})",
        R"({"results":[{"index":0,"relevance_score":0.2},{"index":1,"relevance_score":{"x":1}}]})",
        R"({"results":[{"index":0,"relevance_score":0.2},{"index":1,"relevance_score":1e39}]})",
        R"({"results":[{"index":"0","relevance_score":0.2},{"index":1,"relevance_score":0.4}]})",
    };
    for (const auto& body : bodies) {
        INFO(body);
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(http::HttpResponse{200, body, {}});
        LlamaClient client(transport, options(), 1);
        auto result = client.rerank(request({"first", "second"})).result();
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
        CHECK(transport->calls.load() == 1);
    }
}

/* Every transport failure is the existing LLM code, and one attempt: a rerank is enrichment, so a second wait is a
   worse answer than the cosine order. */
TEST_CASE("llm: a rerank failure maps to an existing code and is never retried", "[llm][rerank]") {
    for (const auto& [status, code] :
         std::vector<std::pair<std::int64_t, core::ErrorCode>>{{429, core::ErrorCode::llm_rate_limited},
                                                               {408, core::ErrorCode::llm_unavailable},
                                                               {500, core::ErrorCode::llm_unavailable},
                                                               {400, core::ErrorCode::llm_invalid_response}}) {
        INFO(status);
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(http::HttpResponse{status, R"({"error":{"message":"no"}})", {}});
        LlamaClient client(transport, options(), 1);
        auto result = client.rerank(request()).result();
        REQUIRE(!result);
        CHECK(result.error().code == code);
        CHECK(transport->calls.load() == 1);
    }
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(
        std::unexpected(core::Error(core::ErrorCode::http_timeout, "curl: timeout", core::TraceId{})));
    LlamaClient client(transport, options(), 1);
    auto result = client.rerank(request()).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_timeout);
    CHECK(transport->calls.load() == 1);
}

/* An empty endpoint is the off switch the caller reads; a direct call with none is a configuration error before any
   transport is touched. An empty text list needs no request and answers an empty vector. */
TEST_CASE("llm: an empty rerank endpoint makes no call and empty texts no request", "[llm][rerank]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    auto local = options();
    local.rerank_endpoint.clear();
    LlamaClient client(transport, local, 1);
    auto result = client.rerank(request()).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_unavailable);
    CHECK(transport->calls.load() == 0);

    auto empty = client.rerank(request({})).result();
    REQUIRE(empty);
    CHECK(empty->empty());
    CHECK(transport->calls.load() == 0);
}

} // namespace aw::smlq_sfw::infra::llm
