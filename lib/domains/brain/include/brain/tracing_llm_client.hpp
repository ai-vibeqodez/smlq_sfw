/** @file tracing_llm_client.hpp trace_llm_client — the ILLMClient decorator that records one metadata-only step per
    generation for the turn journal */

#ifndef BRAIN_TRACING_LLM_CLIENT_HPP
#define BRAIN_TRACING_LLM_CLIENT_HPP

#include "core/llm/illm_client.hpp"
#include "core/trace/turn_trace.hpp"

#include <chrono>
#include <functional>
#include <memory>

namespace aw::smlq_sfw::brain {

/* Wraps the one model client: every `generate` — and every `generate_streaming`, as a `model_turn` step with no
   token counts — becomes one `TurnStep` — its schema's node, the call's latency, the prompt/completion counts and
   its outcome — recorded through the injected writer. `embed` and `rerank` are forwarded untouched: both are
   recall's enrichment, not turn steps. The step carries no prompt or reply text, and a writer that
   cannot record costs the journal a row and never the generation. The clock is injected so a test fixes the latency. */
[[nodiscard]] std::shared_ptr<core::llm::ILLMClient>
trace_llm_client(std::shared_ptr<core::llm::ILLMClient> inner, std::shared_ptr<core::ITurnTraceWriter> writer,
                 std::function<std::chrono::steady_clock::time_point()> clock);

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_TRACING_LLM_CLIENT_HPP
