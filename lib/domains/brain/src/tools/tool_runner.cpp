/** @file tool_runner.cpp The loop itself: generate, answer every call of the turn, generate again — bounded by its
    rounds, its calls, its result budget and its clock */

#include "tool_runner.hpp"

#include "find_tools.hpp"
#include "tool_exposure.hpp"

#include "prompt/token_budget.hpp"
#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

namespace {

/* A stream's deadline reads as the timeout it is. `llm_unavailable` and any code outside the `ILLMClient` contract (docs/LLM.md § The reply contract) both mean that no
   usable turn arrived, which is what the label already says. */
core::LlmStatus llm_status(core::ErrorCode code) {
    switch (code) {
    case core::ErrorCode::llm_timeout:
    case core::ErrorCode::llm_stream_timeout:
        return core::LlmStatus::timeout;
    case core::ErrorCode::llm_rate_limited:
        return core::LlmStatus::rate_limited;
    case core::ErrorCode::llm_invalid_response:
        return core::LlmStatus::invalid_response;
    default:
        return core::LlmStatus::unavailable;
    }
}

/* What the model reads for one call that never ran or failed: a compact object with the stable code, because reading
   the code is how it corrects itself. Never logged — the executor logs its own line, and a result is the model's. */
std::string error_content(const core::Error& error) {
    using nlohmann::json;
    return json{{"error", error.message}, {"code", std::string{error.code_name()}}}.dump();
}

std::string error_content(core::ErrorCode code, std::string message) {
    return error_content(core::Error{code, std::move(message)});
}

/* The names a lookup found, one line's worth: a lookup names tools the catalog ships, so the line may carry them —
   the intent and the query text may not. */
std::string joined(const std::vector<std::string>& names) {
    std::string text;
    for (const auto& name : names) {
        if (!text.empty()) text += ',';
        text += name;
    }
    return text.empty() ? std::string{"-"} : text;
}

/* Whether the round's exposure names a tool: the only catalog this round's calls may address. */
bool exposes(const std::vector<core::ToolSpec>& exposed, const std::string& name) {
    return std::ranges::any_of(exposed, [&name](const core::ToolSpec& spec) { return spec.name == name; });
}

} // namespace

ToolRunner::ToolRunner(std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::IToolExecutor> tools,
                       std::shared_ptr<ToolIndex> tool_index, std::shared_ptr<core::ITelemetry> telemetry,
                       std::int32_t max_rounds, std::function<std::chrono::steady_clock::time_point()> clock,
                       std::shared_ptr<core::ITurnTraceWriter> trace_writer)
    : llm_(std::move(llm)),
      tools_(std::move(tools)),
      tool_index_(std::move(tool_index)),
      telemetry_(std::move(telemetry)),
      trace_(std::move(trace_writer)),
      max_rounds_(max_rounds),
      clock_(std::move(clock)) {}

aw::tpl::threading::tasks::Task<std::expected<ToolRunOutcome, core::Error>>
ToolRunner::run(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id, core::UserId sender_user_id,
                std::vector<core::llm::ChatMessage> messages, aw::tpl::threading::CancellationToken cancel,
                core::llm::delta_fn on_delta, bool owner_confirmed) {
    /* A setting of 0 or a negative number is the same as one: a turn is always asked at least once. */
    const auto max_rounds = static_cast<std::size_t>(std::max<std::int32_t>(max_rounds_, 1));
    /* One catalog read per turn: what the model may call is a snapshot, so a registration cannot land between two
       rounds and make the replay disagree with what the first request offered. */
    const auto catalog = tools_ ? tools_->list_tools(trace_id) : core::ToolCatalog{};
    const auto mode = tool_mode(catalog);
    const bool retrieval = mode == ToolMode::retrieval;
    /* A catalog that fits is offered whole; one over the bound offers the metatool alone until a lookup replaces it. */
    auto exposed = retrieval ? std::vector<core::ToolSpec>{find_tools_spec()} : catalog.specs;
    /* What a lookup changed, applied after the round's calls so it takes effect in the next request and never
       mid-round. */
    bool pending_all = false;
    std::vector<std::string> pending_names;
    std::size_t lookups = 0;
    const auto started = clock_();
    std::size_t rounds = 0;
    std::size_t calls = 0;
    std::size_t result_tokens = 0;
    std::vector<std::string> seen_ids;
    std::string last_reply;
    std::int32_t prompt_tokens = 0;
    std::int32_t completion_tokens = 0;

    /* One observation per turn, whatever ended it — a failed generation included, because the attempt is what the
       histogram counts. Declared after `rounds`, so it reads a live value on every return path. */
    struct Rounds {
        core::ITelemetry& telemetry;
        const std::size_t& rounds;
        ~Rounds() { telemetry.observe_tool_rounds(rounds); }
    } report{*telemetry_, rounds};

    const auto elapsed = [this, &started] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(clock_() - started);
    };

    /* One journal step per call that really ran: the registered name, never an argument or a result. */
    const auto record_tool = [this, trace_id](const std::string& name, core::TurnStepStatus status,
                                              std::chrono::steady_clock::time_point call_started) {
        if (!trace_) return;
        core::TurnStep step;
        step.trace_id = trace_id;
        step.kind = core::TurnStepKind::tool_exec;
        step.status = status;
        step.latency_ms = std::chrono::duration_cast<std::chrono::milliseconds>(clock_() - call_started).count();
        step.tool_calls.push_back(name);
        trace_->record(std::move(step));
    };

    /* The reply read as it is written: a turn with nothing to call has one generation and that generation is the
     * reply, so it is the one round that streams. Its attempt is reported like any other before the answer is looked
     * at, and it carries no token counts — the stream's contract is the text and nothing else. */
    if (on_delta && exposed.empty()) {
        core::llm::GenerateRequest request;
        request.trace_id = trace_id;
        request.messages = std::move(messages);
        const auto generation_started = clock_();
        auto text = co_await llm_->generate_streaming(std::move(request), cancel, std::move(on_delta));
        telemetry_->observe_llm_generation(clock_() - generation_started);
        telemetry_->llm_request(text ? core::LlmStatus::ok : llm_status(text.error().code));
        ++rounds;
        if (!text) co_return std::unexpected(std::move(text.error()));
        tel::Debug("brain: tool loop trace_id={} chat_id={} rounds={} calls={} reply_len={}", trace_id, chat_id, rounds,
                   calls, text->size());
        co_return ToolRunOutcome{std::move(*text), 0, 0, rounds, calls, false, {}};
    }

    while (rounds < max_rounds) {
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        /* Between rounds, never inside one: a generation has its own 45 s and two retries, and narrowing it here
           would silently drop them. What this bound owns is how long the loop keeps asking. */
        if (rounds > 0 && elapsed() >= kMessageBudget) break;
        core::llm::GenerateRequest request;
        request.trace_id = trace_id;
        request.messages = messages;
        request.tools = exposed;
        const auto generation_started = clock_();
        auto result = co_await llm_->generate(std::move(request), cancel);
        /* Reported before the answer is looked at: the completion happened, whatever it said. */
        telemetry_->observe_llm_generation(clock_() - generation_started);
        telemetry_->llm_request(result ? core::LlmStatus::ok : llm_status(result.error().code));
        ++rounds;
        if (!result) co_return std::unexpected(std::move(result.error()));
        prompt_tokens = result->prompt_tokens;
        completion_tokens = result->completion_tokens;
        if (result->tool_calls.empty()) {
            tel::Debug("brain: tool loop trace_id={} chat_id={} rounds={} calls={} reply_len={}", trace_id, chat_id,
                       rounds, calls, result->reply.size());
            co_return ToolRunOutcome{
                std::move(result->reply), prompt_tokens, completion_tokens, rounds, calls, false, {}};
        }
        /* The text of a turn that also asked for work: not the reply, but the best answer if a bound stops the loop
           before the model writes one. */
        if (!result->reply.empty()) last_reply = result->reply;
        /* No generation is left to read this round's results, so the turn ends on what the model wrote. */
        if (rounds == max_rounds) break;

        /* How many lookups this round ran: one, and the second is the reference's duplicate-call lesson. */
        std::size_t round_lookups = 0;
        auto turn_calls = result->tool_calls;
        for (std::size_t index = 0; index < turn_calls.size(); ++index) {
            auto& call = turn_calls.at(index);
            /* An id the server omitted or repeated is synthesized from the round and the call, so the replay always
               correlates; a server id that happens to be the synthesized one is stepped past rather than reused. */
            if (call.id.empty() || std::ranges::find(seen_ids, call.id) != seen_ids.end()) {
                call.id = fmt::format("call_{}_{}", rounds, index);
                while (std::ranges::find(seen_ids, call.id) != seen_ids.end())
                    call.id.push_back('_');
            }
            seen_ids.push_back(call.id);
        }
        core::llm::ChatMessage assistant;
        assistant.role = "assistant";
        assistant.content = result->reply;
        assistant.tool_calls = turn_calls;
        messages.push_back(std::move(assistant));

        for (std::size_t index = 0; index < turn_calls.size(); ++index) {
            if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
            const auto& call = turn_calls.at(index);
            core::ToolResult answer;
            if (index >= kMaxCallsPerRound) {
                answer = {call.id,
                          error_content(core::ErrorCode::tool_calls_exceeded, "one round runs at most four tool calls"),
                          true};
            } else if (elapsed() >= kMessageBudget) {
                answer = {call.id,
                          error_content(core::ErrorCode::tool_rounds_exceeded, "the turn's time budget is exhausted"),
                          true};
            } else if (!tools_) {
                answer = {call.id, error_content(core::ErrorCode::tool_unavailable, "no tool executor is configured"),
                          true};
            } else if (!exposes(exposed, call.name)) {
                /* A catalog name outside the round's exposure is not a tool this request offered: the retrieval mode
                   is never a list the model can address whole. */
                answer = {call.id,
                          error_content(core::ErrorCode::tool_unknown, "the tool is not in this round's catalog"),
                          true};
            } else if (retrieval && call.name == kFindToolsName) {
                /* Brain's own metatool: it never reaches the executor, and its two bounds are the loop's. */
                if (round_lookups >= kMaxLookupsPerRound) {
                    answer = {call.id, error_content(core::ErrorCode::tool_calls_exceeded, "one lookup runs per round"),
                              true};
                } else if (lookups >= kMaxLookupsPerMessage) {
                    answer = {call.id,
                              error_content(core::ErrorCode::tool_calls_exceeded, "two lookups run per message"), true};
                } else {
                    const auto lookup_started = clock_();
                    auto outcome = co_await find_tools_call(tool_index_, catalog, trace_id, call.arguments_json);
                    /* The call is the metatool's own: one counter and one latency under its label, however the
                       ranking went. */
                    telemetry_->tool_call(core::ToolName::find_tools,
                                          outcome.result.is_error ? core::ToolStatus::refused : core::ToolStatus::ok);
                    telemetry_->observe_tool_execution(core::ToolName::find_tools, clock_() - lookup_started);
                    record_tool(call.name,
                                outcome.result.is_error ? core::TurnStepStatus::error : core::TurnStepStatus::ok,
                                lookup_started);
                    if (outcome.status) {
                        /* A refused argument ran no lookup, so it spends none of the two: only a ranking counts. */
                        ++lookups;
                        ++round_lookups;
                        telemetry_->tool_lookup(*outcome.status);
                        /* The names are the catalog's own words; the intent, the mood and the query text are not
                           logged at all. */
                        tel::Debug("brain: tool lookup trace_id={} tools={} count={} status={}", trace_id,
                                   joined(outcome.expose), outcome.expose.size(),
                                   core::tool_lookup_status_name(*outcome.status));
                        if (*outcome.status != core::ToolLookupStatus::ok) {
                            tel::Warn("brain: tool lookup trace_id={} status={} — every tool is exposed", trace_id,
                                      core::tool_lookup_status_name(*outcome.status));
                        }
                    }
                    answer = std::move(outcome.result);
                    answer.call_id = call.id;
                    if (outcome.expose_all) {
                        pending_all = true;
                        pending_names.clear();
                    } else if (!outcome.expose.empty()) {
                        pending_all = false;
                        pending_names = std::move(outcome.expose);
                    }
                }
            } else if (result_tokens >= kResultBudgetTokens) {
                /* Every call id is answered, and a call with no budget left to report is answered with that. */
                answer = {
                    call.id,
                    error_content(core::ErrorCode::tool_calls_exceeded, "the turn's tool-result budget is exhausted"),
                    true};
            } else {
                core::ToolInvocation invocation{trace_id,   chat_id,
                                                message_id, sender_user_id,
                                                call,       std::min(kToolTimeout, kMessageBudget - elapsed())};
                invocation.owner_confirmed = owner_confirmed;
                const auto call_started = clock_();
                auto executed = co_await tools_->execute(invocation, cancel);
                if (!executed) {
                    const auto timed_out = executed.error().code == core::ErrorCode::tool_timeout;
                    record_tool(call.name, timed_out ? core::TurnStepStatus::timeout : core::TurnStepStatus::error,
                                call_started);
                } else {
                    record_tool(call.name, core::TurnStepStatus::ok, call_started);
                }
                /* A failed call is a result the model reads and corrects from; a cancelled turn has no model left,
                   so it leaves as the loop's own cancellation. */
                if (!executed) {
                    if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
                    answer = {call.id, error_content(executed.error()), true};
                } else {
                    answer = std::move(*executed);
                    answer.call_id = call.id;
                    ++calls;
                    if (answer.confirmation_required) {
                        co_return ToolRunOutcome{.reply = {},
                                                 .prompt_tokens = prompt_tokens,
                                                 .completion_tokens = completion_tokens,
                                                 .rounds = rounds,
                                                 .calls = calls,
                                                 .confirmation_pending = true,
                                                 .confirmation_tool = call.name};
                    }
                    /* Cut at a character boundary to what the budget has left; the model reads a shorter result
                       rather than none. The byte estimate is the prompt's own (`estimate_tokens`), so 1,000 tokens
                       and ≈3,000 characters are the same bound the budget table names. */
                    const auto used = detail::estimate_tokens(answer.content);
                    const auto left = kResultBudgetTokens - result_tokens;
                    if (used > left) {
                        answer.content = detail::truncate_head(answer.content, left);
                        result_tokens = kResultBudgetTokens;
                    } else {
                        result_tokens += used;
                    }
                }
            }
            core::llm::ChatMessage tool;
            tool.role = "tool";
            tool.content = std::move(answer.content);
            tool.tool_call_id = std::move(answer.call_id);
            messages.push_back(std::move(tool));
        }

        /* A lookup changed the exposure: it takes effect in the next request, never mid-round. One that could not
           rank leaves the whole catalog, so the model is never without an action. */
        if (pending_all) {
            exposed = catalog.specs;
            pending_all = false;
        } else if (!pending_names.empty()) {
            exposed = lookup_exposure(catalog, pending_names);
            pending_names.clear();
        }
    }
    /* A bound stopped the loop: the last text the model wrote is the reply, and the fallback is the pipeline's to
       publish when there is none. */
    tel::Warn(
        "brain: tool loop bound trace_id={} chat_id={} rounds={} calls={} — the turn ends on what the model wrote",
        trace_id, chat_id, rounds, calls);
    if (!last_reply.empty()) {
        co_return ToolRunOutcome{std::move(last_reply), prompt_tokens, completion_tokens, rounds, calls, false, {}};
    }
    co_return std::unexpected(core::Error{core::ErrorCode::tool_rounds_exceeded,
                                          "the tool loop's bound stopped the turn before a text reply", trace_id});
}

} // namespace aw::smlq_sfw::brain
