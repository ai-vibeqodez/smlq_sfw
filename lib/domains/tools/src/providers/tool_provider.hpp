/** @file tool_provider.hpp IToolProvider — a provider's side of the executor: the tools it contributes and the one call
    it runs */

#ifndef TOOLS_SRC_PROVIDERS_TOOL_PROVIDER_HPP
#define TOOLS_SRC_PROVIDERS_TOOL_PROVIDER_HPP

/* A provider is the domain's own seam, not a `core` one: it is what the registry is built from and what the executor
   dispatches to, and the app never names it. A channel query provider, a notes provider, an MCP provider — each is one
   implementation of this interface, and the executor above them is written once. */

#include "core/error.hpp"
#include "core/tools/tool.hpp"
#include "registry/tool_registry.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <expected>
#include <vector>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::tools {

/* One contributor to the catalog. `tools` is read once, when the executor registers the provider; `execute` runs one
   call of one of those tools.
   The executor owns what every tool shares — the argument gate, the per-call deadline (the token is cancelled at it)
   and the result cap — so a provider owns only its own fields, its own range checks and its answer. The call id is
   stamped by the executor: the model's id is what its result must carry back, and a provider echoing it is a rule
   every provider would have to remember. */
class IToolProvider {
public:
    IToolProvider() = default;
    virtual ~IToolProvider() = default;
    IToolProvider(const IToolProvider&) = delete;
    IToolProvider& operator=(const IToolProvider&) = delete;

    /* The tools this provider brings, in the order they should be exposed: one entry is one callable name and the
       bounded label the executor counts its calls under. */
    [[nodiscard]] virtual std::vector<CatalogEntry> tools() const = 0;

    /* Runs one call, with the arguments the executor's gate already parsed as a JSON object: what a field must be
       stays here, because only the tool knows its schema. A refusal the model should read and recover from is a
       `ToolResult` with `is_error`; a failure of the tool's own machinery is an `Error`, logged before it is returned.
       Everything is passed by value because the coroutine outlives the caller's frame. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments,
            aw::tpl::threading::CancellationToken cancel) = 0;

    /* Ends the work a call left behind — a tool whose answer comes before its work does — and returns once none is
       left: the executor's own stop, run at shutdown after the lane that issued the calls has stopped. A provider whose
       every call ends with `execute` needs nothing here. */
    virtual void stop() {}
};

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_TOOL_PROVIDER_HPP
