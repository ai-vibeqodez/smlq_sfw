/** @file turn_trace.hpp TurnStep, its node and status vocabularies, and ITurnTraceWriter — the metadata-only journal of
    one turn's steps */

#ifndef CORE_TRACE_TURN_TRACE_HPP
#define CORE_TRACE_TURN_TRACE_HPP

/* A turn is a sequence of steps — a generation, an extraction, a tool call — and a trace is what lets a developer see
   them together by the turn's own trace id. The journal is metadata only: a step carries counts, latency, the names of
   the tools a model asked for and an outcome, and no message text, reply prose, prompt, tool argument or tool result.
   That is the contract, not a convention: a field that cannot hold text cannot leak it. */
#include "core/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::core {

/* The stage a step belongs to. The vocabulary is bounded and shared by every producer; a phase adds a value when it
   adds a step, so the table and the CLI never guess from a free-form name. */
enum class TurnStepKind : std::uint8_t {
    query_rewrite,
    model_turn,
    tool_exec,
    facts_extract,
    mood_proposal,
    attitude_proposal,
    confirm_interrupt
};

/* How a step ended. `fallback` is the reply path's own outcome: the generation failed and the fixed reply went out
   instead — or, for a stream that failed behind its first piece, nothing did; the row names the model's outcome. */
enum class TurnStepStatus : std::uint8_t { ok, error, timeout, fallback };

/* One step as the writer receives it. The step index is the store's: a writer assigns it per trace when it inserts,
   so a producer never keeps a counter and two producers of one turn still share one sequence. `tool_calls` is names
   only, because an argument is user or model content. */
struct TurnStep {
    TraceId trace_id;
    TurnStepKind kind = TurnStepKind::model_turn;
    TurnStepStatus status = TurnStepStatus::ok;
    std::int32_t tokens_in = 0;
    std::int32_t tokens_out = 0;
    std::int64_t latency_ms = 0;
    std::vector<std::string> tool_calls;
};

/* The spelling the schema and the log share, one table for both. */
[[nodiscard]] constexpr std::string_view turn_step_kind_name(TurnStepKind kind) noexcept {
    switch (kind) {
    case TurnStepKind::query_rewrite:
        return "query_rewrite";
    case TurnStepKind::model_turn:
        return "model_turn";
    case TurnStepKind::tool_exec:
        return "tool_exec";
    case TurnStepKind::facts_extract:
        return "facts_extract";
    case TurnStepKind::mood_proposal:
        return "mood_proposal";
    case TurnStepKind::attitude_proposal:
        return "attitude_proposal";
    case TurnStepKind::confirm_interrupt:
        return "confirm_interrupt";
    }
    return "model_turn";
}

[[nodiscard]] constexpr std::string_view turn_step_status_name(TurnStepStatus status) noexcept {
    switch (status) {
    case TurnStepStatus::ok:
        return "ok";
    case TurnStepStatus::error:
        return "error";
    case TurnStepStatus::timeout:
        return "timeout";
    case TurnStepStatus::fallback:
        return "fallback";
    }
    return "error";
}

/**
 * The debug journal's write seam: Brain records one step per generation and one per executed tool, and the app owns
 * the implementation. A record is best effort — `record` never throws, never fails a turn and never waits on the store
 * — so tracing cannot become a way for a reply to fail. `stop` drains what is queued and joins the writer; it is
 * idempotent, and a step recorded afterwards is dropped.
 */
class ITurnTraceWriter {
public:
    ITurnTraceWriter() = default;
    virtual ~ITurnTraceWriter() = default;
    ITurnTraceWriter(const ITurnTraceWriter&) = delete;
    ITurnTraceWriter& operator=(const ITurnTraceWriter&) = delete;

    virtual void record(TurnStep step) = 0;
    virtual void stop() = 0;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_TRACE_TURN_TRACE_HPP
