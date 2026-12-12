/** @file executor.hpp IToolExecutor — the query a turn's tool calls go through */

#ifndef CORE_TOOLS_EXECUTOR_HPP
#define CORE_TOOLS_EXECUTOR_HPP

/* The executor as a query on an injected interface: Brain asks what a turn may call and hands every call to it, and
   never sees a registry, a provider, an HTTP client or an MCP server. That is what makes execution a separate domain —
   and a separate container, whenever a networked executor implements these same two methods over the bus. */

#include "core/error.hpp"
#include "core/tools/tool.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <expected>

namespace aw::smlq_sfw::core {

/* The one path a tool call takes. `list_tools` is what a request's exposed catalog is built from — a value, so the
   catalog cannot change under a request — and `execute` is the call itself, bounded by the invocation's deadline and
   by the implementation's result cap. The contract carries no provider, HTTP or MCP type.
   A failing call is a stable `ErrorCode` of this seam (`tool_unknown`, `tool_arguments_invalid`, `tool_timeout`,
   `tool_unavailable`), logged before it is returned; turning one into an error result the model can read is the
   caller's job, not this interface's. */
class IToolExecutor {
public:
    IToolExecutor() = default;
    virtual ~IToolExecutor() = default;
    IToolExecutor(const IToolExecutor&) = delete;
    IToolExecutor& operator=(const IToolExecutor&) = delete;

    /* The catalog as of now: version 0 is empty. Synchronous by contract — it is a snapshot of an in-memory registry,
       and an executor that reaches another process answers it from the catalog its first call filled. */
    [[nodiscard]] virtual ToolCatalog list_tools(TraceId trace_id) const = 0;

    /* One call, run to completion, to its deadline or to the caller's cancellation. A cancelled call answers an
       `Error` rather than a result: the turn it belonged to is gone, so there is no model left to read one. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<ToolResult, Error>>
    execute(ToolInvocation invocation, aw::tpl::threading::CancellationToken cancel) = 0;

    /* Ends the work a call left behind — a tool whose answer comes before its work does, so its job outlives the
       turn — and returns once none is left. The composition root's shutdown step, called once the lane that issued
       the calls has stopped and before the bus is drained; an executor whose every call ends with `execute` needs
       nothing here. A call still inside `execute` is the caller's to end, through its token. */
    virtual void stop() {}
};

} // namespace aw::smlq_sfw::core

#endif // CORE_TOOLS_EXECUTOR_HPP
