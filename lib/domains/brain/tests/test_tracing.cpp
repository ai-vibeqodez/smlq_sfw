/** @file test_tracing.cpp the client decorator: one step per generate — buffered or streamed — the schema's node,
    the counts and the statuses, and no step for an embedding */

#include "brain/tracing_llm_client.hpp"

#include "core/llm/illm_client.hpp"
#include "core/trace/turn_trace.hpp"
#include "core/trace_id.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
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
namespace core = aw::smlq_sfw::core;
namespace brain = aw::smlq_sfw::brain;

namespace {

/* Collects what the decorator recorded; `record` may run on the test's thread only, but the mutex makes the fixture
   independent of that. */
struct RecordingWriter final : core::ITurnTraceWriter {
    mutable std::mutex mu;
    std::vector<core::TurnStep> steps;
    bool stopped = false;

    void record(core::TurnStep step) override {
        std::scoped_lock lock(mu);
        steps.push_back(std::move(step));
    }
    void stop() override { stopped = true; }
};

/* The model, scripted per case: a fixed answer or a fixed error, and the schema the last request named. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::optional<core::ErrorCode> fail_with;
    cllm::ResponseSchema last_schema = cllm::ResponseSchema::reply;
    int streams = 0;
    int reranks = 0;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        last_schema = request.response_schema;
        if (fail_with) co_return std::unexpected(core::Error{*fail_with, "scripted failure", request.trace_id});
        co_return cllm::GenerateResponse{
            .reply = "SECRET REPLY TEXT", .tool_calls = {}, .text = {}, .prompt_tokens = 120, .completion_tokens = 7};
    }
    /* The inner client streams on its own: the decorator must forward to this and not to the buffered `generate`
       above, which is what the interface's default would do. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
    generate_streaming(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken,
                       cllm::delta_fn on_delta) override {
        ++streams;
        if (fail_with) co_return std::unexpected(core::Error{*fail_with, "scripted failure", request.trace_id});
        on_delta("SECRET ");
        on_delta("REPLY TEXT");
        co_return "SECRET REPLY TEXT";
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest) override {
        co_return cllm::EmbeddingResponse{.model = "scripted-embed", .vector = {1.0F, 0.0F}};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    rerank(cllm::RerankRequest) override {
        ++reranks;
        co_return std::vector<float>{0.25F, 0.75F};
    }
};

/* Two clock reads per generation: start and finish five milliseconds apart. */
struct StepClock {
    mutable std::int64_t calls = 0;
    [[nodiscard]] std::chrono::steady_clock::time_point operator()() const {
        return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds{5 * ++calls};
    }
};

cllm::GenerateRequest request_for(core::TraceId trace, cllm::ResponseSchema schema) {
    cllm::GenerateRequest request;
    request.trace_id = std::move(trace);
    request.response_schema = schema;
    return request;
}

} // namespace

TEST_CASE("brain: a traced generation records its counts and never its text", "[brain][trace][RULE-CONTENT-08]") {
    auto inner = std::make_shared<ScriptedLlm>();
    auto writer = std::make_shared<RecordingWriter>();
    auto traced = brain::trace_llm_client(inner, writer, StepClock{});
    const auto trace = core::SequentialTraceIdSource::for_index(1);

    const auto result =
        traced->generate(request_for(trace, cllm::ResponseSchema::reply), aw::tpl::threading::CancellationToken{})
            .result();
    REQUIRE(result.has_value());
    REQUIRE(writer->steps.size() == 1);
    const auto& step = writer->steps.at(0);
    REQUIRE(step.trace_id == trace);
    REQUIRE(step.kind == core::TurnStepKind::model_turn);
    REQUIRE(step.status == core::TurnStepStatus::ok);
    REQUIRE(step.tokens_in == 120);
    REQUIRE(step.tokens_out == 7);
    REQUIRE(step.latency_ms == 5);
    REQUIRE(step.tool_calls.empty());

    /* An embedding is recall's enrichment, not a turn step. */
    const auto embedding = traced->embed(cllm::EmbeddingRequest{.trace_id = trace, .input = "hello"}).result();
    REQUIRE(embedding.has_value());
    REQUIRE(writer->steps.size() == 1);

    /* A rerank is forwarded the same way and records no step either. */
    const auto scores =
        traced->rerank(cllm::RerankRequest{.trace_id = trace, .query = "q", .texts = {"a", "b"}}).result();
    REQUIRE(scores.has_value());
    CHECK(*scores == std::vector<float>{0.25F, 0.75F});
    CHECK(inner->reranks == 1);
    REQUIRE(writer->steps.size() == 1);
}

TEST_CASE("brain: a traced failure carries the schema's status", "[brain][trace]") {
    auto inner = std::make_shared<ScriptedLlm>();
    auto writer = std::make_shared<RecordingWriter>();
    auto traced = brain::trace_llm_client(inner, writer, StepClock{});
    const auto trace = core::SequentialTraceIdSource::for_index(2);

    inner->fail_with = core::ErrorCode::llm_timeout;
    REQUIRE(!traced->generate(request_for(trace, cllm::ResponseSchema::reply), aw::tpl::threading::CancellationToken{})
                 .result()
                 .has_value());
    inner->fail_with = core::ErrorCode::llm_timeout;
    REQUIRE(!traced->generate(request_for(trace, cllm::ResponseSchema::facts), aw::tpl::threading::CancellationToken{})
                 .result()
                 .has_value());
    inner->fail_with = core::ErrorCode::llm_unavailable;
    REQUIRE(!traced->generate(request_for(trace, cllm::ResponseSchema::mood), aw::tpl::threading::CancellationToken{})
                 .result()
                 .has_value());

    REQUIRE(writer->steps.size() == 3);
    REQUIRE(writer->steps.at(0).kind == core::TurnStepKind::model_turn);
    REQUIRE(writer->steps.at(0).status == core::TurnStepStatus::fallback);
    REQUIRE(writer->steps.at(1).kind == core::TurnStepKind::facts_extract);
    REQUIRE(writer->steps.at(1).status == core::TurnStepStatus::timeout);
    REQUIRE(writer->steps.at(2).kind == core::TurnStepKind::mood_proposal);
    REQUIRE(writer->steps.at(2).status == core::TurnStepStatus::error);
    REQUIRE(writer->steps.at(0).tokens_in == 0);
    REQUIRE(writer->steps.at(0).tokens_out == 0);
}

/* A plain-text call that is not the reply names its own node: recall's query rewrite is `query_rewrite`, not a second
   `model_turn` beside the reply. */
TEST_CASE("brain: a request's own step kind is recorded instead of the schema's", "[brain][trace]") {
    auto inner = std::make_shared<ScriptedLlm>();
    auto writer = std::make_shared<RecordingWriter>();
    auto traced = brain::trace_llm_client(inner, writer, StepClock{});
    const auto trace = core::SequentialTraceIdSource::for_index(4);
    auto request = request_for(trace, cllm::ResponseSchema::reply);
    request.step_kind = core::TurnStepKind::query_rewrite;

    const auto result = traced->generate(std::move(request), aw::tpl::threading::CancellationToken{}).result();
    REQUIRE(result.has_value());
    REQUIRE(writer->steps.size() == 1);
    CHECK(writer->steps.at(0).kind == core::TurnStepKind::query_rewrite);
    CHECK(writer->steps.at(0).status == core::TurnStepStatus::ok);
}

/* A stream is the inner client's to make — the decorator forwards, never the buffered `generate` — and it is one
   `model_turn` step like any reply, with no token counts: the stream's contract carries the text and nothing else. */
TEST_CASE("brain: a traced stream is forwarded and recorded as one step with no counts", "[brain][trace]") {
    auto inner = std::make_shared<ScriptedLlm>();
    auto writer = std::make_shared<RecordingWriter>();
    auto traced = brain::trace_llm_client(inner, writer, StepClock{});
    const auto trace = core::SequentialTraceIdSource::for_index(3);
    std::vector<std::string> deltas;

    const auto streamed = traced
                              ->generate_streaming(request_for(trace, cllm::ResponseSchema::reply),
                                                   aw::tpl::threading::CancellationToken{},
                                                   [&deltas](std::string_view piece) { deltas.emplace_back(piece); })
                              .result();
    REQUIRE(streamed.has_value());
    CHECK(*streamed == "SECRET REPLY TEXT");
    CHECK(deltas == std::vector<std::string>{"SECRET ", "REPLY TEXT"});
    REQUIRE(inner->streams == 1);
    REQUIRE(writer->steps.size() == 1);
    CHECK(writer->steps.at(0).kind == core::TurnStepKind::model_turn);
    CHECK(writer->steps.at(0).status == core::TurnStepStatus::ok);
    CHECK(writer->steps.at(0).latency_ms == 5);
    CHECK(writer->steps.at(0).tokens_in == 0);
    CHECK(writer->steps.at(0).tokens_out == 0);

    /* A failed stream is a reply that fell back, as a failed buffered reply is. */
    inner->fail_with = core::ErrorCode::llm_stream_timeout;
    REQUIRE(!traced
                 ->generate_streaming(request_for(trace, cllm::ResponseSchema::reply),
                                      aw::tpl::threading::CancellationToken{}, [](std::string_view) {})
                 .result()
                 .has_value());
    REQUIRE(writer->steps.size() == 2);
    CHECK(writer->steps.at(1).status == core::TurnStepStatus::fallback);
}
