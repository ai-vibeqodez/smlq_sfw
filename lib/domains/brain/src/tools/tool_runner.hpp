/** @file tool_runner.hpp ToolRunner — one message's bounded generate → call → generate loop, inside TurnPipeline */

#ifndef BRAIN_SRC_TOOLS_TOOL_RUNNER_HPP
#define BRAIN_SRC_TOOLS_TOOL_RUNNER_HPP

/* The loop every tool phase plugs into: the model is asked, the calls it asks for are executed through
   `core::IToolExecutor`, their results are appended as `role: "tool"` turns, and it is asked again — at most
   `llm.tools.max_rounds` times. Brain holds the loop and nothing that executes: the registry, the argument gate and
   the providers are `domains/tools` behind the injected core query.
   The catalog is offered whole while it fits the prompt's exposure bound; above it the loop offers `find_tools` and
   answers a lookup itself, replacing the exposure for the next request with the metatool and the tools it found
   (docs/EVENT_FLOW.md § The tool loop). Whatever the mode, a call executes only when the round's exposure names it.
   Four rounds may each cost a generation and four tools, so every dimension has its own bound and the loop stops on
   the first one it crosses, never on hope. A tool that fails is an error result the model reads and corrects from —
   the answer is still published — while a generation that fails is the reply path's own failure and its fallback. */

#include "core/llm/illm_client.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"
#include "core/trace/turn_trace.hpp"
#include "core/types.hpp"
#include "tools/tool_index.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace aw::smlq_sfw::brain {

/* The loop's fixed numbers, each the plan's: four calls a round, 1,000 tokens of results in total, ten seconds a tool
   and ninety seconds a message. `llm.tools.max_rounds` is the one an operator can change. */
inline constexpr std::size_t kMaxCallsPerRound = 4;
inline constexpr std::size_t kResultBudgetTokens = 1000;
inline constexpr std::chrono::milliseconds kToolTimeout{10'000};
inline constexpr std::chrono::milliseconds kMessageBudget{90'000};

/* What one message's loop produced: the text it ends with, the last generation's usage for the log, and how much work
   it took. A turn that never asked for anything is one round and no calls. */
struct ToolRunOutcome {
    std::string reply;
    std::int32_t prompt_tokens = 0;
    std::int32_t completion_tokens = 0;
    std::size_t rounds = 0;
    std::size_t calls = 0;
    /* The call the checkpoint interrupted: the loop stops here and the pipeline asks the owner; the name is the
       registered tool's, never an argument or a nonce. */
    bool confirmation_pending = false;
    std::string confirmation_tool;
};

class ToolRunner final {
public:
    /* `llm` and `tools` are the injected collaborators — absent `tools` means a turn with no catalog to offer — and
       `clock` is the turn's own steady clock, so a test can advance the bounds by hand. `tool_index` is the one
       lookup path a retrieval turn has; absent it, every lookup falls back to the whole catalog. */
    ToolRunner(std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::IToolExecutor> tools,
               std::shared_ptr<ToolIndex> tool_index, std::shared_ptr<core::ITelemetry> telemetry,
               std::int32_t max_rounds, std::function<std::chrono::steady_clock::time_point()> clock,
               std::shared_ptr<core::ITurnTraceWriter> trace_writer = {});

    /* `message_id` is the message the turn answers, 0 for a proactive turn that answers none: a tool that reads or
       marks a message takes it from here, never from an argument the model wrote.
       The prompt's messages in, the reply that ends the turn out. Every generation is one `llm_requests_total`
       increment, one generation observation and, at the end, one `llm_tool_rounds` observation, with the same code the
       log carries. Throws OperationCanceledException when the token fires between rounds or between executions: the
       turn is gone, so no result is owed to anyone.
       `on_delta` asks for the reply as it is written and is honoured by one turn only: a turn with no tool to offer
       has a single generation, and that generation is the reply, so its text goes to the callback as it arrives —
       once, with no retry, as a stream always is. A catalog the model may call is asked with the buffered call
       whatever the caller passes, because a round that asks for work has text that is context and not the reply; so
       is every turn when `on_delta` is empty. Such a turn has no token counts to report. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<ToolRunOutcome, core::Error>>
    run(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id, core::UserId sender_user_id,
        std::vector<core::llm::ChatMessage> messages, aw::tpl::threading::CancellationToken cancel,
        core::llm::delta_fn on_delta = {}, bool owner_confirmed = false);

private:
    std::shared_ptr<core::llm::ILLMClient> llm_;
    std::shared_ptr<core::IToolExecutor> tools_;
    /* The retrieval index a lookup ranks with; Brain owns it, and the catalog snapshot it reads is the turn's. */
    std::shared_ptr<ToolIndex> tool_index_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    /* The turn's journal: one `tool_exec` step per call that actually ran, names only. Absent in a rig that does
       not read the journal. */
    std::shared_ptr<core::ITurnTraceWriter> trace_;
    std::int32_t max_rounds_;
    std::function<std::chrono::steady_clock::time_point()> clock_;
};

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_SRC_TOOLS_TOOL_RUNNER_HPP
