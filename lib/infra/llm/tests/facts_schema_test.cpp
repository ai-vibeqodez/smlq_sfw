/** @file facts_schema_test.cpp The extraction's half of the completion seam: the facts schema in the request body,
    the answer checked only as one JSON object, and the request's own deadline and retry bound */

#include "llm/llama_client.hpp"

#include "core/trace_id.hpp"
#include "transport_fake.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace cllm = aw::smlq_sfw::core::llm;
namespace aw::smlq_sfw::infra::llm {
namespace {

/* An OpenAI-compatible completion envelope around `content`, the way llama.cpp writes it. */
http::HttpResponse ok(std::string content, std::string finish_reason = "stop") {
    nlohmann::json body = {{"choices",
                            {{{"finish_reason", std::move(finish_reason)},
                              {"index", 0},
                              {"message", {{"role", "assistant"}, {"content", std::move(content)}}}}}},
                           {"model", "/models/x.gguf"},
                           {"usage", {{"prompt_tokens", 7}, {"completion_tokens", 3}, {"total_tokens", 10}}}};
    return {200, body.dump(), {}};
}

LlamaClientOptions options() {
    LlamaClientOptions o;
    o.providers.push_back(ProviderOptions{"local", "http://llama-server-cpu:6969", {}, "gemma-test", std::nullopt});
    /* The backoff is real time; keep the test instant. */
    o.retry_delays = {std::chrono::milliseconds{1}, std::chrono::milliseconds{1}};
    return o;
}

/* A facts request over the same two messages: the extraction's shape, which the tail of LlmHandler sends. */
cllm::GenerateRequest facts_request() {
    cllm::GenerateRequest r;
    r.trace_id = core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
    r.messages = {{.role = "system", .content = "you are a test", .tool_calls = {}, .tool_call_id = {}},
                  {.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    r.response_schema = cllm::ResponseSchema::facts;
    return r;
}

} // namespace

/* The extraction names its own schema, and the adapter owns what that schema is: one object holding at most three
   facts of a short key, a short value and a confidence in 0..1 — the bounds brain::LlmHandler range-checks again.
   The answer comes back as text, not as a reply: the two shapes never mix. */
TEST_CASE("llm: a facts request carries the extraction schema and returns text", "[llm]") {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok(R"({"facts": [{"key": "a", "value": "b", "confidence": 0.5}]})"));
    LlamaClient client(transport, options(), 1);
    auto result = client.generate(facts_request(), {}).result();
    REQUIRE(result);
    CHECK(result->text == R"({"facts": [{"key": "a", "value": "b", "confidence": 0.5}]})");
    CHECK(result->reply.empty());
    CHECK(result->tool_calls.empty());
    CHECK(result->prompt_tokens == 7);

    const auto body = nlohmann::json::parse(transport->bodies.front());
    /* A bound that names no output reserve keeps the configured one: the extraction asks for a short deadline and one
       retry, not a shorter answer. */
    REQUIRE(body.at("max_tokens") == 1024);
    REQUIRE(body.at("response_format").at("type") == "json_schema");
    REQUIRE(body.at("response_format").at("json_schema").at("name") == "facts");
    const auto& schema = body.at("response_format").at("json_schema").at("schema");
    CHECK(schema.at("type") == "object");
    CHECK(schema.at("additionalProperties") == false);
    CHECK(schema.at("required") == nlohmann::json{"facts"});
    const auto& list = schema.at("properties").at("facts");
    CHECK(list.at("type") == "array");
    CHECK(list.at("maxItems") == 3);
    const auto& item = list.at("items");
    CHECK(item.at("additionalProperties") == false);
    CHECK(item.at("required") == nlohmann::json{"key", "value", "confidence"});
    CHECK(item.at("properties").at("key") == nlohmann::json{{"type", "string"}, {"minLength", 1}, {"maxLength", 64}});
    CHECK(item.at("properties").at("value") ==
          nlohmann::json{{"type", "string"}, {"minLength", 1}, {"maxLength", 512}});
    CHECK(item.at("properties").at("confidence") == nlohmann::json{{"type", "number"}, {"minimum", 0}, {"maximum", 1}});
}

/* The transport's share of a schema answer is only this: one JSON object. Everything else about the facts array is
   the handler's, so a server that answers an array, prose or nothing at all never reaches it. */
TEST_CASE("llm: a schema answer that is not one JSON object is rejected", "[llm]") {
    const auto run = [](const std::string& content) {
        auto transport = std::make_shared<testing::ScriptedTransport>();
        transport->replies.emplace_back(ok(content));
        LlamaClient client(transport, options(), 1);
        auto result = client.generate(facts_request(), {}).result();
        REQUIRE(!result);
        CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
        CHECK(transport->calls.load() == 1);
    };
    run(R"([{"key": "a", "value": "b", "confidence": 0.5}])");
    run("not json at all");
    run("");

    /* A cut answer is the same refusal as a cut reply: the server stopped mid-object. */
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok(R"({"facts": [)", "length"));
    LlamaClient client(transport, options(), 1);
    auto cut = client.generate(facts_request(), {}).result();
    REQUIRE_FALSE(cut);
    CHECK(cut.error().code == core::ErrorCode::llm_invalid_response);
}

/* The request's bound narrows the configured policy and never widens it: the extraction is a 10 s deadline with one
   retry, whatever the reply's 45 s and two are, and a caller asking for more retries gets the configured two. */
TEST_CASE("llm: the request's bound sets the deadline and can only narrow the retries", "[llm]") {
    {
        auto transport = std::make_shared<testing::ScriptedTransport>();
        for (int i = 0; i < 3; ++i)
            transport->replies.emplace_back(http::HttpResponse{500, "", {}});
        LlamaClient client(transport, options(), 1);
        auto bounded = facts_request();
        bounded.bound = cllm::GenerateBound{std::chrono::milliseconds{10'000}, 1};
        auto result = client.generate(bounded, {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::llm_unavailable);
        /* One attempt and one retry, both under the extraction's deadline. */
        CHECK(transport->calls.load() == 2);
        REQUIRE(transport->timeouts.size() == 2);
        CHECK(transport->timeouts.at(0) == std::chrono::milliseconds{10'000});
        CHECK(transport->timeouts.at(1) == std::chrono::milliseconds{10'000});
    }
    {
        auto transport = std::make_shared<testing::ScriptedTransport>();
        for (int i = 0; i < 3; ++i)
            transport->replies.emplace_back(http::HttpResponse{500, "", {}});
        LlamaClient client(transport, options(), 1);
        auto wider = facts_request();
        wider.bound = cllm::GenerateBound{std::chrono::milliseconds{1'000}, 99};
        REQUIRE_FALSE(client.generate(wider, {}).result());
        CHECK(transport->calls.load() == 3);
        CHECK(transport->timeouts.front() == std::chrono::milliseconds{1'000});
    }
}

} // namespace aw::smlq_sfw::infra::llm
