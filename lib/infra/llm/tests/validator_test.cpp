/** @file validator_test.cpp the envelope → GenerateResponse step on its own: a text turn, a call turn, both, neither,
    every malformed shape, the reply's character limit and the usage counts a bad server can send */

#include "completion_fake.hpp"
#include "response_validator.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::llm {
namespace {

using core::TraceId;
using testing::envelope;
using testing::ok;
using testing::tool_turn;
using testing::trace;
using testing::wire_call;

} // namespace

/* Every shape that is not a turn: a cut body, a cut turn, an empty turn, a malformed call, more calls than a round
   may run. Each is one stable code, never an exception. */
TEST_CASE("llm: malformed and empty completions are invalid responses", "[llm]") {
    struct Shape {
        const char* name;
        http::HttpResponse response;
    };
    const std::vector<Shape> shapes = {
        /* A valid prefix cut mid-string: the connection or the body ended early. */
        {"truncated body", {200, R"json({"choices":[{"message":{"content":"truncat")json", {}}},
        {"empty string content, no call", ok("")},
        {"reply over 4096 characters", ok(std::string(4097, 'a'))},
        {"cut by max_tokens, empty content", {200, envelope("", "length"), {}}},
        {"cut by max_tokens, with calls",
         tool_turn("", nlohmann::json::array({wire_call("c1", "look", "{}")}), "length")},
        {"no choices", {200, R"({"choices":[]})", {}}},
        {"not JSON at all", {200, "<html>oops</html>", {}}},
        {"calls is not an array", tool_turn("hi", R"({"id":"c1"})")},
        {"a call is not an object", tool_turn("hi", nlohmann::json::array({42}))},
        {"a call has no function", tool_turn("hi", nlohmann::json::array({nlohmann::json{{"id", "c1"}}}))},
        {"a call has no name",
         tool_turn("hi", nlohmann::json::parse(R"([{"id":"c1","function":{"arguments":"{}"}}])"))},
        {"arguments are not a JSON object", tool_turn("", nlohmann::json::array({wire_call("c1", "look", "42")}))},
        {"arguments are not JSON at all", tool_turn("", nlohmann::json::array({wire_call("c1", "look", "{oops")}))},
        {"more than four calls",
         tool_turn("", nlohmann::json::array({wire_call("c1", "look", "{}"), wire_call("c2", "look", "{}"),
                                              wire_call("c3", "look", "{}"), wire_call("c4", "look", "{}"),
                                              wire_call("c5", "look", "{}")}))},
    };
    for (const auto& shape : shapes) {
        auto result = validate_completion(shape.response, trace());
        INFO("shape: " << shape.name);
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
    }
}

/* A call turn: no text at all, one or more calls with their arguments left as the model wrote them. */
TEST_CASE("llm: a call-only turn is a valid turn and its calls keep their arguments", "[llm]") {
    auto result = validate_completion(
        tool_turn(nullptr, nlohmann::json::array({wire_call("c1", "look", R"({"q":"x"})")})), trace());
    REQUIRE(result);
    CHECK(result->reply.empty());
    REQUIRE(result->tool_calls.size() == 1);
    CHECK(result->tool_calls.front().id == "c1");
    CHECK(result->tool_calls.front().name == "look");
    CHECK(result->tool_calls.front().arguments_json == R"({"q":"x"})");

    /* Parallel calls, an inline arguments object and a missing id: all three are the same valid turn. */
    auto parallel = validate_completion(
        tool_turn("посмотрю", nlohmann::json::array({wire_call("c1", "look", R"({"q":"x"})"),
                                                     wire_call("", "look", nlohmann::json{{"q", "y"}})})),
        trace());
    REQUIRE(parallel);
    REQUIRE(parallel->tool_calls.size() == 2);
    CHECK(parallel->reply == "посмотрю");
    CHECK(parallel->tool_calls.at(1).id.empty());
    CHECK(parallel->tool_calls.at(1).arguments_json == R"({"q":"y"})");
}

/* A turn with neither text nor a call is nothing to answer. */
TEST_CASE("llm: a turn with neither text nor a call is an invalid response", "[llm]") {
    const auto result = validate_completion(tool_turn(nullptr, nullptr), trace());
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::llm_invalid_response);
}

/* The limit is in characters, counted the way the schema's maxLength counts them: 300 Cyrillic characters are 600
   bytes and well inside 4,096. And a null on the wire is a missing field, not a rejection — nlohmann's value() throws
   on it, and an exception out of the validator would leave the question without even the fallback. */
TEST_CASE("llm: the reply limit counts characters, and a null field is a missing one", "[llm]") {
    std::string cyrillic;
    for (int i = 0; i < 300; ++i)
        cyrillic += "я";
    REQUIRE(cyrillic.size() == 600);
    auto accepted = validate_completion(ok(cyrillic), trace());
    REQUIRE(accepted);
    CHECK(accepted->reply == cyrillic);
    auto at_limit = validate_completion(ok(std::string(4096, 'a')), trace());
    REQUIRE(at_limit);
    CHECK(at_limit->reply.size() == 4096);

    auto nulls = nlohmann::json::parse(envelope("hi"));
    nulls.at("choices").at(0).at("finish_reason") = nullptr;
    nulls.at("usage") = {{"prompt_tokens", nullptr}, {"completion_tokens", 3}};
    auto tolerates = validate_completion({200, nulls.dump(), {}}, trace());
    REQUIRE(tolerates);
    CHECK(tolerates->reply == "hi");
    CHECK(tolerates->prompt_tokens == 0);
    CHECK(tolerates->completion_tokens == 3);
}

/* The usage block is the server's word, and it must not be able to throw the reply away. nlohmann's
   get<int32_t>() static_casts, so an oversized count silently arrives negative — int64's maximum reads as -1 — and
   the log and the metric would report it as fact. Clamped, and a negative count reads as zero. */
TEST_CASE("llm: an oversized usage block is clamped and the reply still arrives", "[llm]") {
    auto envelope_with_usage = [](std::int64_t prompt, std::uint64_t completion) {
        auto body = nlohmann::json::parse(envelope("hi"));
        body.at("usage") = {{"prompt_tokens", prompt}, {"completion_tokens", completion}, {"total_tokens", 10}};
        return http::HttpResponse{200, body.dump(), {}};
    };
    constexpr auto kMaxCount = std::numeric_limits<std::int32_t>::max();
    auto result = validate_completion(
        envelope_with_usage(std::numeric_limits<std::int64_t>::max(), std::numeric_limits<std::uint64_t>::max()),
        trace());
    REQUIRE(result);
    CHECK(result->reply == "hi");
    CHECK(result->prompt_tokens == kMaxCount);
    CHECK(result->completion_tokens == kMaxCount);
    /* Negative is the same refusal: the metrics take a count, not a signed artefact of a bad response. */
    auto negative = validate_completion(envelope_with_usage(-5, 3), trace());
    REQUIRE(negative);
    CHECK(negative->prompt_tokens == 0);
    CHECK(negative->completion_tokens == 3);
}

/* A model can write its native call as content. The validator recovers it only on a tool request and only when
   the envelope carried no native call; the block leaves the text and the parameter values follow the exposed schema. */
TEST_CASE("llm: invoke content becomes a call and leaves no markup", "[llm]") {
    const auto find =
        core::ToolSpec{"find_tools", "найти",
                       R"({"type":"object","properties":{"intent":{"type":"string"},"mood":{"type":"string"}}})", ""};
    const auto invoke = std::string{"<invoke name=\"find_tools\">\n"
                                    "<parameter name=\"intent\">Отправить фото</parameter>\n"
                                    "<parameter name=\"mood\">игриво</parameter>\n"
                                    "</invoke>"};
    const auto recovered = validate_completion(ok(invoke), trace(), {}, std::vector<core::ToolSpec>{find});
    REQUIRE(recovered);
    CHECK(recovered->reply.empty());
    REQUIRE(recovered->tool_calls.size() == 1);
    CHECK(recovered->tool_calls.front().name == "find_tools");
    CHECK(nlohmann::json::parse(recovered->tool_calls.front().arguments_json) ==
          nlohmann::json{{"intent", "Отправить фото"}, {"mood", "игриво"}});

    /* Without a tool request the same text is a reply, not a call. */
    const auto text = validate_completion(ok(invoke), trace());
    REQUIRE(text);
    CHECK(text->tool_calls.empty());
    CHECK(text->reply == invoke);
}

TEST_CASE("llm: invoke parameters follow the exposed schema and an unknown tool is left to the tool gate", "[llm]") {
    const auto remove = core::ToolSpec{
        "delete_messages", "удалить",
        R"({"type":"object","properties":{"chat_id":{"type":"integer"},"message_ids":{"type":"array"},"silent":{"type":"boolean"},"text":{"type":"string"}}})",
        ""};
    const auto recovered = validate_completion(
        ok("<invoke name=\"delete_messages\"><parameter name=\"chat_id\">42</parameter>"
           "<parameter name=\"message_ids\">[1,2]</parameter><parameter name=\"silent\">true</parameter>"
           "<parameter name=\"text\">\"ok\"</parameter></invoke>"),
        trace(), {}, std::vector<core::ToolSpec>{remove});
    REQUIRE(recovered);
    REQUIRE(recovered->tool_calls.size() == 1);
    CHECK(nlohmann::json::parse(recovered->tool_calls.front().arguments_json) ==
          nlohmann::json{
              {"chat_id", 42}, {"message_ids", nlohmann::json::array({1, 2})}, {"silent", true}, {"text", "ok"}});

    const auto unknown = validate_completion(ok(R"(<invoke name="mystery"><parameter name="x">1</parameter></invoke>)"),
                                             trace(), {}, std::vector<core::ToolSpec>{remove});
    REQUIRE(unknown);
    REQUIRE(unknown->tool_calls.size() == 1);
    CHECK(unknown->tool_calls.front().name == "mystery");
    CHECK(unknown->tool_calls.front().arguments_json == R"({"x":1})");
}

TEST_CASE("llm: a malformed invoke, more than four calls or oversized arguments are invalid responses", "[llm]") {
    const auto find =
        core::ToolSpec{"find_tools", "найти", R"({"type":"object","properties":{"intent":{"type":"string"}}})", ""};
    const auto malformed =
        validate_completion(ok(R"(<invoke name="find_tools"><parameter name="intent">x</parameter>)"), trace(), {},
                            std::vector<core::ToolSpec>{find});
    REQUIRE_FALSE(malformed);
    CHECK(malformed.error().code == core::ErrorCode::llm_invalid_response);

    std::string five;
    for (int index = 0; index < 5; ++index)
        five += R"(<invoke name="find_tools"><parameter name="intent">x</parameter></invoke>)";
    const auto too_many = validate_completion(ok(five), trace(), {}, std::vector<core::ToolSpec>{find});
    REQUIRE_FALSE(too_many);
    CHECK(too_many.error().code == core::ErrorCode::llm_invalid_response);

    const std::string long_text(4500, 'x');
    const auto long_invoke =
        std::string{R"(<invoke name="find_tools"><parameter name="intent">)"} + long_text + "</parameter></invoke>";
    /* The reply bound is on the text left after the markup; the call's own 8 KiB bound still holds. */
    const auto accepted = validate_completion(ok(long_invoke), trace(), {}, std::vector<core::ToolSpec>{find});
    REQUIRE(accepted);
    REQUIRE(accepted->tool_calls.size() == 1);
    CHECK(accepted->tool_calls.front().arguments_json.size() > 4096);
    const auto rejected_without_tools = validate_completion(ok(long_invoke), trace());
    REQUIRE_FALSE(rejected_without_tools);
}

} // namespace aw::smlq_sfw::infra::llm
