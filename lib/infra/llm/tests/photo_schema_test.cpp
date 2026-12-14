/** @file photo_schema_test.cpp The photo tool's half of the completion seam: the two schemas in the request body — the
    engineered prompt and the verdict on a picture — each answered as one JSON object, under the request's own bound */

#include "llm/llama_client.hpp"

#include "core/trace_id.hpp"
#include "transport_fake.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>

namespace cllm = aw::smlq_sfw::core::llm;
namespace aw::smlq_sfw::infra::llm {
namespace {

/* An OpenAI-compatible completion envelope around `content`, the way llama.cpp writes it. */
http::HttpResponse ok(std::string content) {
    nlohmann::json body = {{"choices",
                            {{{"finish_reason", "stop"},
                              {"index", 0},
                              {"message", {{"role", "assistant"}, {"content", std::move(content)}}}}}},
                           {"model", "/models/x.gguf"},
                           {"usage", {{"prompt_tokens", 7}, {"completion_tokens", 3}, {"total_tokens", 10}}}};
    return {200, body.dump(), {}};
}

LlamaClientOptions options() {
    LlamaClientOptions o;
    o.providers.push_back(ProviderOptions{"local", "http://llama-server-cpu:6969", {}, "gemma-test", std::nullopt});
    o.retry_delays = {std::chrono::milliseconds{1}, std::chrono::milliseconds{1}};
    return o;
}

cllm::GenerateRequest side_call(cllm::ResponseSchema schema, cllm::GenerateBound bound) {
    cllm::GenerateRequest r;
    r.trace_id = core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
    r.messages = {{.role = "system", .content = "you are a test", .tool_calls = {}, .tool_call_id = {}},
                  {.role = "user", .content = "hello", .tool_calls = {}, .tool_call_id = {}}};
    r.response_schema = schema;
    r.bound = bound;
    return r;
}

/* One side call over the scripted transport: the parsed request body and what the client answered. */
struct Sent {
    nlohmann::json body;
    std::expected<cllm::GenerateResponse, core::Error> answer;
};

Sent send(cllm::ResponseSchema schema, cllm::GenerateBound bound, std::string content) {
    auto transport = std::make_shared<testing::ScriptedTransport>();
    transport->replies.emplace_back(ok(std::move(content)));
    LlamaClient client(transport, options(), 1);
    auto answer = client.generate(side_call(schema, bound), {}).result();
    REQUIRE(transport->bodies.size() == 1);
    return {nlohmann::json::parse(transport->bodies.front()), std::move(answer)};
}

} // namespace

/* The tool names the schema and the adapter owns it: one object holding a non-empty prompt and a negative prompt, each
   within the image generator's bound on a prompt, so a server that honours the schema cannot answer one the generator
   would refuse. The answer comes back as text and as nothing else. */
TEST_CASE("llm: a photo prompt request carries the prompt schema and returns text", "[llm]") {
    auto sent = send(cllm::ResponseSchema::photo_prompt, {std::chrono::milliseconds{45'000}, 1, 512},
                     R"({"prompt": "a woman, freckles", "negative_prompt": "text"})");
    REQUIRE(sent.answer);
    CHECK(sent.answer->text == R"({"prompt": "a woman, freckles", "negative_prompt": "text"})");
    CHECK(sent.answer->reply.empty());
    CHECK(sent.answer->tool_calls.empty());

    CHECK(sent.body.at("max_tokens") == 512);
    CHECK(sent.body.at("temperature") == options().temperature);
    const auto& format = sent.body.at("response_format");
    REQUIRE(format.at("type") == "json_schema");
    const auto& named = format.at("json_schema");
    CHECK(named.at("name") == "photo_prompt");
    CHECK(named.at("strict") == true);
    const auto& schema = named.at("schema");
    CHECK(schema.at("type") == "object");
    CHECK(schema.at("additionalProperties") == false);
    CHECK(schema.at("required") == nlohmann::json::array({"prompt", "negative_prompt"}));
    CHECK(schema.at("properties").at("prompt") ==
          nlohmann::json{{"type", "string"}, {"minLength", 1}, {"maxLength", 2000}});
    CHECK(schema.at("properties").at("negative_prompt") == nlohmann::json{{"type", "string"}, {"maxLength", 2000}});
}

/* The verdict is a boolean and a short correction — never prose the tool would have to read — and the two schemas
   never mix: a request names one, and the body carries that one alone. */
TEST_CASE("llm: a photo verdict request carries the verdict schema", "[llm]") {
    auto sent = send(cllm::ResponseSchema::photo_verdict, {std::chrono::milliseconds{20'000}, 1, 64},
                     R"({"accepted": false, "fix": "the hair is blonde"})");
    REQUIRE(sent.answer);
    CHECK(sent.answer->text == R"({"accepted": false, "fix": "the hair is blonde"})");
    CHECK(sent.body.at("max_tokens") == 64);

    const auto& named = sent.body.at("response_format").at("json_schema");
    REQUIRE(named.at("name") == "photo_verdict");
    const auto& schema = named.at("schema");
    CHECK(schema.at("type") == "object");
    CHECK(schema.at("additionalProperties") == false);
    CHECK(schema.at("required") == nlohmann::json::array({"accepted", "fix"}));
    CHECK(schema.at("properties").at("accepted") == nlohmann::json{{"type", "boolean"}});
    CHECK(schema.at("properties").at("fix") == nlohmann::json{{"type", "string"}, {"maxLength", 600}});
}
} // namespace aw::smlq_sfw::infra::llm
