/** @file tracing_llm_client.cpp TracingLlmClient: the clock around one generate — buffered or streamed — the
    schema's node, the counts and the one status the step carries */

#include "brain/tracing_llm_client.hpp"

#include "core/types.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {
namespace {

core::TurnStepKind kind_of(core::llm::ResponseSchema schema) {
    switch (schema) {
    case core::llm::ResponseSchema::reply:
        return core::TurnStepKind::model_turn;
    case core::llm::ResponseSchema::facts:
        return core::TurnStepKind::facts_extract;
    case core::llm::ResponseSchema::mood:
        return core::TurnStepKind::mood_proposal;
    case core::llm::ResponseSchema::attitude:
        return core::TurnStepKind::attitude_proposal;
    case core::llm::ResponseSchema::photo_prompt:
    case core::llm::ResponseSchema::photo_verdict:
        /* The photo tool is handed the raw client, so these never reach a traced one; a step is a model turn if one
         * ever does. */
        return core::TurnStepKind::model_turn;
    }
    return core::TurnStepKind::model_turn;
}

/* A reply that failed is the fallback reply: `TurnPipeline` always publishes the fixed text on that path. The two
   tails answer their own schemas, so a timeout stays a timeout there and any other failure is an error. */
core::TurnStepStatus status_of(core::TurnStepKind kind, const core::Error& error) {
    if (kind == core::TurnStepKind::model_turn) return core::TurnStepStatus::fallback;
    if (error.code == core::ErrorCode::llm_timeout) return core::TurnStepStatus::timeout;
    return core::TurnStepStatus::error;
}

class TracingLlmClient final : public core::llm::ILLMClient {
public:
    TracingLlmClient(std::shared_ptr<core::llm::ILLMClient> inner, std::shared_ptr<core::ITurnTraceWriter> writer,
                     std::function<std::chrono::steady_clock::time_point()> clock)
        : inner_(std::move(inner)),
          writer_(std::move(writer)),
          clock_(std::move(clock)) {}

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override {
        const core::TraceId trace = request.trace_id;
        const core::TurnStepKind kind = request.step_kind.value_or(kind_of(request.response_schema));
        const auto started = clock_();
        try {
            auto result = co_await inner_->generate(std::move(request), cancel);
            record(trace, kind, result ? result->prompt_tokens : 0, result ? result->completion_tokens : 0,
                   result ? nullptr : &result.error(), started);
            co_return std::move(result);
        } catch (const aw::tpl::OperationCanceledException&) {
            cancelled(trace, kind, started);
            throw;
        }
    }

    /* Forwarded, never inherited: the interface's default would route a stream through this wrapper's own
       `generate`, and the husband would wait for a whole reply again. One `model_turn` step, with no token counts —
       the stream's contract carries the text and nothing else. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
    generate_streaming(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                       core::llm::delta_fn on_delta) override {
        const core::TraceId trace = request.trace_id;
        const core::TurnStepKind kind = request.step_kind.value_or(core::TurnStepKind::model_turn);
        const auto started = clock_();
        try {
            auto result = co_await inner_->generate_streaming(std::move(request), cancel, std::move(on_delta));
            record(trace, kind, 0, 0, result ? nullptr : &result.error(), started);
            co_return std::move(result);
        } catch (const aw::tpl::OperationCanceledException&) {
            cancelled(trace, kind, started);
            throw;
        }
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override {
        co_return co_await inner_->embed(std::move(request));
    }

    /* Like an embedding, a rerank is recall's enrichment and not a turn step: forwarded without a journal row. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    rerank(core::llm::RerankRequest request) override {
        co_return co_await inner_->rerank(std::move(request));
    }

private:
    [[nodiscard]] std::int64_t elapsed(std::chrono::steady_clock::time_point started) const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(clock_() - started).count();
    }

    /* The step happened even though its answer will not be used: one error row, then the runner's own cancellation
       path continues. */
    void cancelled(const core::TraceId& trace, core::TurnStepKind kind, std::chrono::steady_clock::time_point started) {
        if (!writer_) return;
        core::TurnStep step;
        step.trace_id = trace;
        step.kind = kind;
        step.status = core::TurnStepStatus::error;
        step.latency_ms = elapsed(started);
        writer_->record(std::move(step));
    }

    /* A null `failure` is an answer: an `ok` step with its counts. */
    void record(const core::TraceId& trace, core::TurnStepKind kind, std::int32_t tokens_in, std::int32_t tokens_out,
                const core::Error* failure, std::chrono::steady_clock::time_point started) {
        if (!writer_) return;
        core::TurnStep step;
        step.trace_id = trace;
        step.kind = kind;
        step.latency_ms = elapsed(started);
        if (failure != nullptr) {
            step.status = status_of(kind, *failure);
        } else {
            step.tokens_in = tokens_in;
            step.tokens_out = tokens_out;
        }
        writer_->record(std::move(step));
    }

    std::shared_ptr<core::llm::ILLMClient> inner_;
    std::shared_ptr<core::ITurnTraceWriter> writer_;
    std::function<std::chrono::steady_clock::time_point()> clock_;
};

} // namespace

std::shared_ptr<core::llm::ILLMClient> trace_llm_client(std::shared_ptr<core::llm::ILLMClient> inner,
                                                        std::shared_ptr<core::ITurnTraceWriter> writer,
                                                        std::function<std::chrono::steady_clock::time_point()> clock) {
    return std::make_shared<TracingLlmClient>(std::move(inner), std::move(writer), std::move(clock));
}

} // namespace aw::smlq_sfw::brain
