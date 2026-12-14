/** @file tool_registry.hpp ToolRegistry — the name index and the catalog of the tools one executor serves */

#ifndef TOOLS_SRC_REGISTRY_TOOL_REGISTRY_HPP
#define TOOLS_SRC_REGISTRY_TOOL_REGISTRY_HPP

/* The catalog's own index, one entry per tool name, each naming the route that serves it and the bounded label its
   calls are counted under. Local providers register once while the graph is built; the MCP server lists replace their
   own tools whenever a refresh finds a changed revision. The registry is guarded by a mutex, so a background refresh
   and a list or a call on another thread see one consistent catalog. */

#include "core/telemetry/itelemetry.hpp"
#include "core/tools/tool.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace aw::smlq_sfw::tools {

/* One tool a provider contributes: the spec the model is shown and the metric label its calls are counted under. The
   two travel together because the label is the registry's bounded vocabulary, never the name the model wrote — a
   provider that named its own label in a metric would make the label set unbounded. */
struct CatalogEntry {
    core::ToolName label = core::ToolName::unknown;
    core::ToolSpec spec;
};

/* The server-visible name of one listed MCP tool: what `IMcpClient::call_tool` is given. The catalog's name is the
   stable `mcp__<server>__<tool>` spelling the model sees; this pair stays on the route and never in the catalog. */
struct McpRoute {
    std::string server;
    std::string remote_tool;

    [[nodiscard]] friend bool operator==(const McpRoute&, const McpRoute&) = default;
};

/* Where one catalog name goes: a local provider slot, or the MCP server and remote tool that answer it. The MCP arm
   is the one route the executor does not hand to a provider instance. */
struct ToolRoute {
    core::ToolName label = core::ToolName::unknown;
    std::size_t slot = 0;
    std::optional<McpRoute> mcp;
};

/* One listed tool to merge into the catalog: the spec the model reads and the route that answers it. */
struct McpToolEntry {
    core::ToolSpec spec;
    McpRoute route;
};

/* What one merge accepted and refused: the tools in the MCP catalog after it, and how many entries each rule refused.
   The provider counts the refused ones in `mcp_tools_rejected_total`, one reason per entry. */
struct McpMergeReport {
    std::size_t accepted = 0;
    std::size_t rejected_name = 0;
    std::size_t rejected_bound = 0;
};

class ToolRegistry {
public:
    /* The catalog's MCP ceiling and the merged catalog's own: the per-server bound sits in the provider that lists one
       server. A tool past either is refused with `reason="bound"`. */
    static constexpr std::size_t kMaxMcpTools = 32;
    static constexpr std::size_t kMaxCatalogTools = 64;

    /* Adds one local provider's tools under `slot`. A name registered twice keeps its first owner and is logged: two
       providers claiming one name is a wiring defect, not a configuration one, and dispatching by "whichever was
       registered last" would make it a silent one. */
    void add(std::size_t slot, const std::vector<CatalogEntry>& entries);

    /* Replaces every MCP route with `entries`, the one merge a refresh performs. A name another route already owns is
       refused and logged; an entry past the MCP or the catalog cap is refused silently. A refusal never overwrites the
       route that owns the name. The version advances only when the resulting catalog differs from the one before. */
    [[nodiscard]] McpMergeReport replace_mcp(const std::vector<McpToolEntry>& entries);

    /* The route serving `name`, if any. A `std::string` rather than a view, so a lookup on every call does not
       allocate to compare: the call's name is the string it searches for. */
    [[nodiscard]] std::optional<ToolRoute> route_of(const std::string& name) const;

    /* The metric label of `name`: `unknown` for a name nobody serves, which is the one series an unknown call lands in
       rather than a label the model wrote. */
    [[nodiscard]] core::ToolName label_of(const std::string& name) const;

    /* The catalog the model is shown: every spec in catalog order, and the version it was read at. The version counts
       every registration and every MCP merge that changed the set, so 0 is the empty catalog; a cache keyed on it sees
       a new number whenever the set can have changed. */
    [[nodiscard]] core::ToolCatalog catalog() const;

private:
    mutable std::mutex mutex_;
    std::int32_t version_{0};
    std::vector<core::ToolSpec> specs_;
    std::unordered_map<std::string, ToolRoute> routes_;
};

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_REGISTRY_TOOL_REGISTRY_HPP
