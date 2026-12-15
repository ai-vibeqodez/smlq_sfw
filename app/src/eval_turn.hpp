/** @file eval_turn.hpp run_eval_turn — one eval case through the production turn pipeline, without Telegram */

#ifndef APP_SRC_EVAL_TURN_HPP
#define APP_SRC_EVAL_TURN_HPP

/* The headless eval command's whole job: read one case, seed a temporary store with its fixtures, run one turn through
   the real graph with the real tool executor, and report what the turn left — the outbound reply, the model's real
   tool calls with their arguments, the tool results replayed to it, the checkpoint's state and the reply's token
   usage. The only collaborators a caller may inject are the model client (the offline test's scripted one), the
   temperature and the reply's output reserve. */

#include "core/config.hpp"
#include "core/error.hpp"
#include "core/llm/illm_client.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::app {

struct EvalTurnDeps {
    /* Empty builds the configured real client; the offline test passes a scripted one. */
    std::shared_ptr<core::llm::ILLMClient> llm;
    std::optional<double> temperature;
    std::optional<std::int32_t> max_tokens;
};

struct EvalTurnResult {
    std::string reply;
    std::vector<std::string> tool_calls;
    /* The same calls with the arguments the model wrote, plus the results the next generation was asked to read. */
    std::vector<core::ToolCall> tool_call_details;
    std::vector<std::string> tool_results;
    /* "CONFIRM" when the turn's checkpoint interrupted a destructive proposal, "SEND" for an ordinary reply. */
    std::string state;
    std::int64_t tokens_in = 0;
    std::int64_t tokens_out = 0;
};

/* One case JSON object through the graph. A malformed case, an unknown tool, a failed turn or a timeout is an
   `Error`; a completed turn (even one whose model answer is poor) is a result. */
[[nodiscard]] std::expected<EvalTurnResult, core::Error>
run_eval_turn(const core::Config& config, const std::filesystem::path& case_path, const EvalTurnDeps& deps = {});

/* The one line the process prints for the harness: the prefix keeps it separable from the logger's console lines. */
[[nodiscard]] std::string eval_turn_json(const EvalTurnResult& result);

} // namespace aw::smlq_sfw::app

#endif // APP_SRC_EVAL_TURN_HPP
