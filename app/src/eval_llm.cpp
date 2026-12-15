/** @file eval_llm.cpp the eval's recording model wrapper and its terminal-step journal */

#include "eval_llm.hpp"

#include <algorithm>
#include <utility>

namespace aw::smlq_sfw::app {

aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
EvalLlm::generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) {
    /* A query rewrite is part of the production recall path and is not what the suite grades; let the real client
       answer it when a case has history. */
    if (request.step_kind == core::TurnStepKind::query_rewrite)
        co_return co_await inner_->generate(std::move(request), cancel);

    /* The side schemas are not part of the prompt/tool-selection eval: neutral answers keep a turn to the reply
       generation(s) and avoid depending on the embedding, mood or vision services. */
    if (request.response_schema != core::llm::ResponseSchema::reply) {
        core::llm::GenerateResponse response;
        switch (request.response_schema) {
        case core::llm::ResponseSchema::facts:
            response.text = R"({"facts":[]})";
            break;
        case core::llm::ResponseSchema::mood:
            response.text = R"({"valence_delta":0.0,"arousal_delta":0.0,"energy_delta":0.0})";
            break;
        case core::llm::ResponseSchema::attitude:
            response.text = R"({"closeness_delta":0.0,"trust_delta":0.0})";
            break;
        case core::llm::ResponseSchema::photo_prompt:
            response.text = R"({"prompt":"P","negative_prompt":"N"})";
            break;
        case core::llm::ResponseSchema::photo_verdict:
            response.text = R"({"accepted":true,"fix":""})";
            break;
        case core::llm::ResponseSchema::reply:
            break;
        }
        co_return response;
    }
    {
        std::scoped_lock lock(mu_);
        for (const auto& message : request.messages) {
            if (message.role != "tool") continue;
            if (std::ranges::find(tool_results_, message.content) == tool_results_.end())
                tool_results_.push_back(message.content);
        }
    }
    auto result = co_await inner_->generate(std::move(request), cancel);
    if (result) {
        std::scoped_lock lock(mu_);
        for (const auto& call : result->tool_calls)
            calls_.push_back(call);
        tokens_in_ += result->prompt_tokens;
        tokens_out_ += result->completion_tokens;
    }
    co_return result;
}

aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
EvalLlm::embed(core::llm::EmbeddingRequest) {
    co_return core::llm::EmbeddingResponse{.model = "eval-embed", .vector = {1.0F, 0.0F}};
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
EvalLlm::rerank(core::llm::RerankRequest request) {
    co_return std::vector<float>(request.texts.size(), 0.0F);
}

std::vector<core::ToolCall> EvalLlm::calls() const {
    std::scoped_lock lock(mu_);
    return calls_;
}

std::vector<std::string> EvalLlm::tool_results() const {
    std::scoped_lock lock(mu_);
    return tool_results_;
}

std::pair<std::int64_t, std::int64_t> EvalLlm::tokens() const {
    std::scoped_lock lock(mu_);
    return {tokens_in_, tokens_out_};
}

void EvalTraceWriter::record(core::TurnStep step) {
    std::scoped_lock lock(mu_);
    const bool confirmation = step.kind == core::TurnStepKind::confirm_interrupt;
    if (confirmation) confirmation_ = true;
    if (confirmation || step.kind == core::TurnStepKind::mood_proposal ||
        (step.kind == core::TurnStepKind::model_turn && step.status == core::TurnStepStatus::fallback)) {
        terminal_ = true;
    }
    cv_.notify_all();
}

bool EvalTraceWriter::wait_terminal(std::chrono::milliseconds timeout) const {
    std::unique_lock lock(mu_);
    return cv_.wait_for(lock, timeout, [this] { return terminal_; });
}

bool EvalTraceWriter::confirmation() const {
    std::scoped_lock lock(mu_);
    return confirmation_;
}

} // namespace aw::smlq_sfw::app
