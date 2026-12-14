/** @file tool_executor.hpp ToolExecutor — the registry, the argument gate and the one bounded execution path */

#ifndef TOOLS_SRC_EXECUTOR_TOOL_EXECUTOR_HPP
#define TOOLS_SRC_EXECUTOR_TOOL_EXECUTOR_HPP

/* The implementation of `core::IToolExecutor` the domain ships: a set of providers, the catalog they make, and the
   single path every call takes. Its own factory — not the public header — is what adds the providers a build ships,
   because that is the only place allowed to know a concrete one. */

#include "core/mcp/mcp.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"
#include "providers/mcp_provider.hpp"
#include "providers/tool_provider.hpp"
#include "registry/tool_registry.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <vector>

namespace aw::smlq_sfw::tools {

class ToolExecutor final : public core::IToolExecutor {
public:
    /* `clock` is the steady clock the call's latency is measured on, injected so a test drives it and the factory
       picks the real one — the domain reads no ambient time. */
    using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    explicit ToolExecutor(std::shared_ptr<core::ITelemetry> telemetry, clock_fn clock);

    /* Adds one local provider and registers its tools. Call it while the graph is being built, before the first call:
       after it the local set stays fixed, while the MCP provider's merges are the only catalog changes a running
       process makes. Every lookup takes the registry's mutex, so a merge on the refresh thread and a call on the pool
       see one consistent catalog. */
    void add_provider(std::unique_ptr<IToolProvider> provider);

    /* Installs the MCP provider, starts its background refresh and gives its routes to the registry. The factory calls
       it once when `mcp.enabled` built a client; a client that cannot list a server merges nothing and never fails a
       start. The clock is the one the per-server sixty-second refresh window is measured on. */
    void add_mcp_client(std::shared_ptr<core::IMcpClient> client, clock_fn clock);

    [[nodiscard]] core::ToolCatalog list_tools(core::TraceId trace_id) const override;

    /* The one path: the name decides the provider, the gate parses the arguments, the provider runs under the call's
       deadline, and the answer is capped and stamped with the call's own id. Whatever the outcome, this is the call's
       one log line and its one count — the trace, the tool's bounded label and the code, never the arguments or the
       result. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, aw::tpl::threading::CancellationToken cancel) override;

    /* Every provider's stop, in registration order: the one path's answer is the last thing a call does, so only a
       provider that left work behind does anything here. */
    void stop() override;

private:
    /* The body, before the call is measured and counted: one `ToolStatus` comes out of what it answered. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    run(core::ToolInvocation invocation, aw::tpl::threading::CancellationToken cancel);

    std::shared_ptr<core::ITelemetry> telemetry_;
    clock_fn clock_;
    std::vector<std::unique_ptr<IToolProvider>> providers_;
    ToolRegistry registry_;
    /* Declared after the registry so its destructor joins the refresh thread while the registry it writes still
       exists. */
    std::shared_ptr<McpToolProvider> mcp_;
};

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_EXECUTOR_TOOL_EXECUTOR_HPP
