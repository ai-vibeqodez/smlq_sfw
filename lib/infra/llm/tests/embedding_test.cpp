/** @file embedding_test.cpp The embedding seam: request shape, the dimension pin, every rejection path */

#include "llm/llama_client.hpp"

#include "core/trace_id.hpp"
#include "transport_fake.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cllm = aw::smlq_sfw::core::llm;
namespace aw::smlq_sfw::infra::llm {
namespace {

/* A deterministic vector: the tests never read its values, only its size and that it parses. */
std::vector<double> values(std::size_t dimension) {
    std::vector<double> out;
    out.reserve(dimension);
    for (std::size_t index = 0; index < dimension; ++index)
        out.push_back(static_cast<double>(index) / static_cast<double>(dimension));
    return out;
}

/* The live llama.cpp shape, as captured in tools/wiremock/__files/llm/embeddings-success.json. */
http::HttpResponse embedding_ok(std::size_t dimension) {
    nlohmann::json item = {{"object", "embedding"}, {"index", 0}, {"embedding", values(dimension)}};
    nlohmann::json body = {{"object", "list"}, {"model", "whatever-the-server-says"}, {"data", {item}}};
    return {200, body.dump(), {}};
}

LlamaClientOptions options() {
    LlamaClientOptions o;
    o.providers.push_back(ProviderOptions{"local", "http://llama-server-cpu:6969", {}, "gemma-test", std::nullopt});
    o.embedding_providers.push_back(
        ProviderOptions{"local-embed", "http://llama-embed-cpu:6969", {}, "nomic-embed-test", 768});
    return o;
}

cllm::EmbeddingRequest embedding_request(std::string input) {
    return cllm::EmbeddingRequest{core::SequentialTraceIdSource::for_index(1), std::move(input)};
}

} // namespace

/* Pins the documented embedding defaults: one attempt, a 2 s connect and a 10 s deadline; a provider that names no
   dimension accepts the model's own answer. */
TEST_CASE("llm: the embedding defaults are the documented ones", "[llm][embedding]") {
    const LlamaClientOptions defaults;
    REQUIRE(defaults.embedding_connect_timeout == std::chrono::milliseconds{2'000});
    REQUIRE(defaults.embedding_total_timeout == std::chrono::milliseconds{10'000});
    REQUIRE_FALSE(ProviderOptions{}.dimension.has_value());
}

TEST_CASE("llm: an embedding request is the configured model and the one input", "[llm][embedding]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(embedding_ok(768));
    LlamaClient client(transport, options(), 1);
    auto result = client.embed(embedding_request("hello")).result();
    REQUIRE(result);
    REQUIRE(transport->calls.load() == 1);
    REQUIRE(transport->urls.front() == "http://llama-embed-cpu:6969/v1/embeddings");
    REQUIRE(transport->timeouts.front() == std::chrono::milliseconds{10'000});
    const auto body = nlohmann::json::parse(transport->bodies.front());
    REQUIRE(body.size() == 2);
    REQUIRE(body.at("model") == "nomic-embed-test");
    REQUIRE(body.at("input") == "hello");
    /* The model the response names is not trusted: the configured name is what labels the stored vector, so a config
       change is what orphans the old rows. */
    REQUIRE(result->model == "nomic-embed-test");
    REQUIRE(result->vector.size() == 768);
}

/* The model decides the dimension; an embedding provider's configured dimension is the build's expectation. A
   different answer is a skip with its own code — and it is never retried, because an embedding is enrichment, not a
   reply. */
TEST_CASE("llm: a vector of the wrong dimension is embedding_dimension_mismatch, one call only", "[llm][embedding]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(embedding_ok(767));
    LlamaClient client(transport, options(), 1);
    auto result = client.embed(embedding_request("hello")).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::embedding_dimension_mismatch);
    CHECK(transport->calls.load() == 1);
}

TEST_CASE("llm: an empty input is refused before the transport runs", "[llm][embedding]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    LlamaClient client(transport, options(), 1);
    auto result = client.embed(embedding_request("")).result();
    REQUIRE(!result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    CHECK(transport->calls.load() == 0);
}

TEST_CASE("llm: an embedding HTTP failure maps to the same codes as a completion, without a retry",
          "[llm][embedding]") {
    for (const auto& [status, code] :
         std::vector<std::pair<std::int64_t, core::ErrorCode>>{{429, core::ErrorCode::llm_rate_limited},
                                                               {408, core::ErrorCode::llm_unavailable},
                                                               {500, core::ErrorCode::llm_unavailable},
                                                               {400, core::ErrorCode::llm_invalid_response},
                                                               {404, core::ErrorCode::llm_invalid_response}}) {
        INFO(status);
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(http::HttpResponse{status, R"({"error":{"message":"no"}})", {}});
        LlamaClient client(transport, options(), 1);
        auto result = client.embed(embedding_request("hello")).result();
        REQUIRE(!result);
        CHECK(result.error().code == code);
        CHECK(transport->calls.load() == 1);
    }
}

TEST_CASE("llm: a malformed embedding envelope is llm_invalid_response", "[llm][embedding]") {
    const std::vector<std::string> bodies{
        "not json",
        "[]",
        R"({"data": []})",
        R"({"data": [{}]})",
        R"({"data": [{"embedding": "not-an-array"}]})",
        R"({"data": [{"embedding": ["x"]}]})",
        /* 1e39 is past float's range: it would arrive as infinity and poison every cosine it was compared in. */
        R"({"data": [{"embedding": [1e39]}]})",
    };
    for (const auto& body : bodies) {
        INFO(body);
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(http::HttpResponse{200, body, {}});
        auto local = options();
        local.embedding_providers.front().dimension = 1;
        LlamaClient client(transport, std::move(local), 1);
        auto result = client.embed(embedding_request("hello")).result();
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    }
}

} // namespace aw::smlq_sfw::infra::llm
