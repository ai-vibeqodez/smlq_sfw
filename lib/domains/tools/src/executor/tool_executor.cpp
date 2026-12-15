/** @file tool_executor.cpp ToolExecutor — registration, the catalog read, and one call's bounded execution; the
    domain's factory */

#include "executor/tool_executor.hpp"

#include "providers/channel_tools.hpp"
#include "providers/management_tools.hpp"
#include "providers/notes_tools.hpp"
#include "providers/record_audio.hpp"
#include "providers/take_photo.hpp"
#include "providers/tool_json.hpp"
#include "validate/arguments.hpp"
#include "validate/scope.hpp"

#include "telemetry/logger.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/when_any.hpp>

#include <fmt/format.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;

/* How much of a result the model is shown. The cap sits on the one execution path rather than in each provider, so a
   tool added later inherits it and no provider has to know the number. */
constexpr std::size_t kMaxResultBytes = std::size_t{8} * 1024;

bool is_continuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0U) == 0x80U;
}

/* The result cut to the cap at a code point boundary: the model reads a shorter answer rather than a broken string,
   the same rule the prompt builder's cuts follow. */
std::string_view capped(std::string_view content) {
    if (content.size() <= kMaxResultBytes) return content;
    std::size_t cut = kMaxResultBytes;
    while (cut > 0 && is_continuation(content.at(cut)))
        --cut;
    return content.substr(0, cut);
}

/* The caller's cancellation and the call's deadline as one signal for the provider, dropped when the call ends: the
   turn's token lives as long as the run, so one callback per call would accumulate. */
class DeadlineLink {
public:
    DeadlineLink(threading::CancellationToken cancel, std::shared_ptr<threading::CancellationTokenSource> deadline)
        : cancel_(std::move(cancel)),
          deadline_(std::move(deadline)),
          registration_(cancel_.register_callback([deadline = deadline_] { deadline->cancel(); })) {}
    ~DeadlineLink() {
        if (registration_ != 0) std::ignore = cancel_.unregister_callback(registration_);
    }
    DeadlineLink(const DeadlineLink&) = delete;
    DeadlineLink& operator=(const DeadlineLink&) = delete;
    DeadlineLink(DeadlineLink&&) = delete;
    DeadlineLink& operator=(DeadlineLink&&) = delete;

private:
    threading::CancellationToken cancel_;
    std::shared_ptr<threading::CancellationTokenSource> deadline_;
    std::uint64_t registration_{0};
};

/* The wait the provider is raced against: sleeping on the call's own token ends it at the deadline and at the caller's
   cancellation alike, and the executor reads which of the two it was from the tokens afterwards. A cancelled sleep
   completes this task with an exception, which is still a completion: the race only compares identity, so nothing
   reads the failure and neither token's reason is lost. */
tasks::Task<void> deadline_wait(std::chrono::milliseconds timeout, threading::CancellationToken token) {
    co_await tasks::async_sleep(timeout, token);
    co_return;
}

/* One failed call, and its one log line: the trace, the tool and the code — never the arguments or the result. */
std::expected<core::ToolResult, core::Error> refuse(core::Error error, std::string_view tool) {
    tel::Error("tools: call failed trace_id={} tool={} code={}: {}", error.trace_id, tool, error.code_name(),
               error.message);
    return std::unexpected(std::move(error));
}

/* What the answer means for the counter and the line: a result the model corrects from is a refusal, a result is an
   answer, and an `Error` is the executor's own failure. */
core::ToolStatus status_of(const std::expected<core::ToolResult, core::Error>& answered) {
    if (!answered) return core::ToolStatus::error;
    return answered->is_error ? core::ToolStatus::refused : core::ToolStatus::ok;
}

} // namespace

ToolExecutor::ToolExecutor(std::shared_ptr<core::ITelemetry> telemetry, clock_fn clock)
    : telemetry_(std::move(telemetry)),
      clock_(std::move(clock)) {}

void ToolExecutor::add_provider(std::unique_ptr<IToolProvider> provider) {
    registry_.add(providers_.size(), provider->tools());
    providers_.push_back(std::move(provider));
}

void ToolExecutor::add_mcp_client(std::shared_ptr<core::IMcpClient> client, clock_fn clock) {
    mcp_ = std::make_shared<McpToolProvider>(
        std::move(client), telemetry_, clock ? std::move(clock) : clock_fn{std::chrono::steady_clock::now}, registry_);
    mcp_->start();
}

core::ToolCatalog ToolExecutor::list_tools(core::TraceId) const {
    return registry_.catalog();
}

void ToolExecutor::stop() {
    /* The MCP refresh thread joins first, so no list is in flight when the provider's client is stopped next. */
    if (mcp_) mcp_->stop();
    for (const auto& provider : providers_)
        provider->stop();
}

tasks::Task<std::expected<core::ToolResult, core::Error>> ToolExecutor::execute(core::ToolInvocation invocation,
                                                                                threading::CancellationToken cancel) {
    /* The label is read before the call, from the registry: a name the model wrote becomes a series only through the
       enum, and a name nobody serves is `unknown`. The trace outlives the invocation, which the body takes by value. */
    const auto trace = invocation.trace_id;
    const auto label = registry_.label_of(invocation.call.name);
    const auto started = clock_();
    auto answered = co_await run(std::move(invocation), cancel);
    const auto status = status_of(answered);
    telemetry_->tool_call(label, status);
    telemetry_->observe_tool_execution(label, std::chrono::duration<double>(clock_() - started));
    /* A failed call logged itself, before it was answered: one line per call, and never the arguments or the result. */
    if (status == core::ToolStatus::error) co_return answered;
    tel::Debug("tools: call trace_id={} tool={} status={} bytes={}", trace, core::tool_name(label),
               core::tool_status_name(status), answered->content.size());
    co_return answered;
}

tasks::Task<std::expected<core::ToolResult, core::Error>> ToolExecutor::run(core::ToolInvocation invocation,
                                                                            threading::CancellationToken cancel) {
    const auto trace = invocation.trace_id;
    const auto tool = invocation.call.name;
    /* Read before the invocation moves into the provider: the executor stamps the id its answer must carry back. */
    const auto call_id = invocation.call.id;
    const auto timeout = invocation.timeout;

    const auto route = registry_.route_of(tool);
    if (!route) {
        co_return refuse(core::Error{core::ErrorCode::tool_unknown, "no such tool is registered", trace}, tool);
    }
    auto arguments = parse_arguments(trace, invocation.call.arguments_json);
    if (!arguments) {
        co_return refuse(std::move(arguments.error()), tool);
    }
    /* The turn's own scope, before a provider is chosen or any work is started: a call that names another chat or
       user runs nothing — no query, no command — and the model reads the one refusal it can correct from. The line
       names the key it read, never the value the model wrote. A management tool is the owner-command path's caller:
       its target may be another user or chat because the owner's own gate (RULE-ACCESS-08) authorizes it, while a
       message operation's chat is still checked against the triggering chat by that gate before any nonce or row. */
    if (route->label != core::ToolName::management) {
        if (const auto key = scope_violation(invocation, *arguments); !key.empty()) {
            const auto code = code_name(core::ErrorCode::invalid_operation);
            telemetry_->tool_scope_refused(registry_.label_of(tool));
            tel::Warn(
                "tools: call refused trace_id={} tool={} argument={} code={} — the argument names a chat or a user "
                "outside the turn",
                trace, tool, key, code);
            auto answer = refusal(fmt::format("the argument '{}' names a chat or a user outside this turn", key), code);
            answer.call_id = call_id;
            co_return answer;
        }
    }

    if (route->mcp && !mcp_) {
        co_return refuse(core::Error{core::ErrorCode::tool_unavailable, "the MCP route has no client", trace}, tool);
    }
    auto deadline = std::make_shared<threading::CancellationTokenSource>(timeout);
    const DeadlineLink link{cancel, deadline};
    auto work =
        route->mcp
            ? mcp_->call(route->mcp->server, route->mcp->remote_tool, std::move(invocation), std::move(*arguments),
                         deadline->token())
            : providers_.at(route->slot)->execute(std::move(invocation), std::move(*arguments), deadline->token());
    auto waited = deadline_wait(timeout, deadline->token());
    /* ponytail: a hung provider outlives its call — a timer-only token cancelling the loser is the thorough form. */
    const auto finished = co_await tasks::when_any(work, waited);
    if (finished == waited) {
        /* The timer ended the wait first. A cancelled turn is not a slow tool: the code says which one happened, and
           the loop drops either instead of showing it to a model that is no longer there. */
        if (cancel.is_cancellation_requested()) {
            co_return refuse(core::Error{core::ErrorCode::tool_unavailable, "the turn was cancelled", trace}, tool);
        }
        co_return refuse(core::Error{core::ErrorCode::tool_timeout, "the tool did not answer in time", trace}, tool);
    }
    /* The provider answered, so the timer has nothing left to wait for. Its state is read first: cancelling the
       shared deadline is also how the pending sleep is dropped, and a token cancelled here reads "expired" afterwards. */
    const auto deadline_fired = deadline->token().is_cancellation_requested();
    deadline->cancel();
    std::expected<core::ToolResult, core::Error> answered =
        std::unexpected(core::Error{core::ErrorCode::tool_unavailable, "the tool could not run", trace});
    try {
        answered = co_await work;
    } catch (...) {
        /* A provider that throws is a tool that failed, never a turn that failed: the code below names which bound
           cut it, and the provider's own text never reaches the log. */
        if (cancel.is_cancellation_requested()) {
            answered = std::unexpected(core::Error{core::ErrorCode::tool_unavailable, "the turn was cancelled", trace});
        } else if (deadline_fired) {
            answered =
                std::unexpected(core::Error{core::ErrorCode::tool_timeout, "the tool did not answer in time", trace});
        }
    }
    if (!answered) {
        /* A provider that failed without a trace is stamped with the call's, so the one line names the turn it belongs
           to; one that carries its own keeps it. */
        if (answered.error().trace_id.empty()) answered.error().trace_id = trace;
        co_return refuse(std::move(answered.error()), tool);
    }
    answered->call_id = call_id;
    answered->content = std::string{capped(answered->content)};
    co_return answered;
}

std::shared_ptr<core::IToolExecutor> create_tool_executor(std::shared_ptr<core::ITelemetry> telemetry,
                                                          std::shared_ptr<core::channel::IChannelQueries> queries,
                                                          std::shared_ptr<aw::tobus::IEventBus> bus,
                                                          std::shared_ptr<core::IMemoryStore> memory,
                                                          std::shared_ptr<core::llm::ILLMClient> llm, PhotoDeps photo,
                                                          VoiceDeps voice, McpDeps mcp, ManagementDeps management) {
    /* The one place a concrete provider may be named: a build's provider set is added here with the phase that ships
       it, and nothing above this factory names one. A family whose seam is absent registers no tool — a state
       `ChannelParts` allows and a real channel never is — so the catalog is the set that can actually answer. */
    auto executor = std::make_shared<ToolExecutor>(std::move(telemetry), std::chrono::steady_clock::now);
    /* The picture family keeps its own handles to the three the families below move from, and the speech family to
     * the bus: a moved-from bus would read as no bus. */
    const auto photo_bus = bus;
    const auto photo_memory = memory;
    const auto photo_llm = llm;
    if (!queries) {
        tel::Warn("tools: no channel read side — the channel tools are not registered");
    } else {
        executor->add_provider(make_list_chats_tool(queries));
        executor->add_provider(make_view_messages_around_tool(queries));
        executor->add_provider(make_search_messages_tool(queries));
        executor->add_provider(make_search_chats_tool(queries));
        if (!bus) {
            tel::Warn("tools: no event bus — react_with_emoji is not registered");
        } else {
            executor->add_provider(make_reaction_tool(std::move(bus), std::move(queries)));
        }
    }
    if (!memory || !llm) {
        tel::Warn("tools: no note store or model client — the notes tools are not registered");
    } else {
        executor->add_provider(make_remember_note_tool(memory, llm));
        executor->add_provider(make_search_notes_tool(std::move(memory), std::move(llm)));
    }
    /* The photo family: a picture is engineered, generated and judged, so the spec, the generator, the describer, the
     * store, the client and the bus are all of a piece — any one missing and the tool is not registered rather than
     * registered to answer a refusal. */
    if (!photo.spec || !photo.generator || !photo.describer) {
        tel::Warn("tools: no character spec, image generator or describer — take_photo is not registered");
    } else if (!photo_bus || !photo_memory || !photo_llm) {
        tel::Warn("tools: no bus, note store or model client — take_photo is not registered");
    } else {
        executor->add_provider(make_take_photo_tool(
            {photo_bus, photo_memory, photo_llm, photo.spec, photo.generator, photo.describer, photo.husband_user_id}));
    }
    /* The speech family: the synthesizer is built only while voice is on, so a build with the section off registers
     * no tool rather than one that answers a refusal — the model cannot ask for what is not there. */
    if (!voice.tts) {
        tel::Debug("tools: no synthesizer — record_audio is not registered");
    } else if (!photo_bus) {
        tel::Warn("tools: no event bus — record_audio is not registered");
    } else {
        executor->add_provider(make_record_audio_tool({photo_bus, voice.tts, voice.husband_user_id, voice.max_chars}));
    }
    /* The management family: the owner's own command path behind the channel's typed seam. A channel without the
       management half (a fake, never the production factory) contributes no tool, so the model is never offered an
       operation the build cannot answer. */
    if (!management.management) {
        tel::Warn("tools: no channel management — the management tools are not registered");
    } else {
        executor->add_provider(make_management_tools(std::move(management.management)));
    }
    /* The MCP family: no server is listed until its refresh thread runs, and a server that cannot answer contributes
       nothing rather than failing the build. */
    if (mcp.client) executor->add_mcp_client(std::move(mcp.client), std::move(mcp.clock));
    return executor;
}

} // namespace aw::smlq_sfw::tools
