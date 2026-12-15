/** @file eval_llm.hpp EvalLlm and EvalTraceWriter — the headless eval's recording model wrapper and journal */

#ifndef APP_SRC_EVAL_LLM_HPP
#define APP_SRC_EVAL_LLM_HPP

/* The eval command runs the production pipeline with a real reply client and every side service left out: this
   wrapper records the model's real tool calls and returns the neutral schema answers the eval does not grade. It is
   app-owned wiring, not a seam inside Brain: Brain sees one ordinary ILLMClient. */

#include "core/error.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace/turn_trace.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::app {

/* What the eval's one turn asked the model for: the reply's calls with their arguments, the distinct tool results the
   next generation was asked to read, and the usage of the reply generations. The pipeline's own loop decides whether a
   call runs; this is the GenerateResponse side of that decision. */
class EvalLlm final : public core::llm::ILLMClient {
public:
    explicit EvalLlm(std::shared_ptr<core::llm::ILLMClient> inner)
        : inner_(std::move(inner)) {}

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    rerank(core::llm::RerankRequest request) override;

    [[nodiscard]] std::vector<core::ToolCall> calls() const;
    [[nodiscard]] std::vector<std::string> tool_results() const;
    [[nodiscard]] std::pair<std::int64_t, std::int64_t> tokens() const;

private:
    std::shared_ptr<core::llm::ILLMClient> inner_;
    mutable std::mutex mu_;
    std::vector<core::ToolCall> calls_;
    std::vector<std::string> tool_results_;
    std::int64_t tokens_in_ = 0;
    std::int64_t tokens_out_ = 0;
};

/* The pipeline's journal for one eval turn: it keeps the steps and wakes the command when the turn's terminal step
   arrives — a confirmation interrupt, the mood tail after a reply, or the fallback a failed reply publishes. */
class EvalTraceWriter final : public core::ITurnTraceWriter {
public:
    void record(core::TurnStep step) override;
    void stop() override {}

    [[nodiscard]] bool wait_terminal(std::chrono::milliseconds timeout) const;
    [[nodiscard]] bool confirmation() const;

private:
    mutable std::mutex mu_;
    mutable std::condition_variable cv_;
    bool terminal_ = false;
    bool confirmation_ = false;
};

} // namespace aw::smlq_sfw::app

#endif // APP_SRC_EVAL_LLM_HPP
