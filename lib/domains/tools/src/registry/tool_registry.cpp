/** @file tool_registry.cpp ToolRegistry: one provider's tools at a time, the MCP merge, and the catalog they make */

#include "registry/tool_registry.hpp"

#include "telemetry/logger.hpp"

#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

[[nodiscard]] bool same_spec(const core::ToolSpec& left, const core::ToolSpec& right) {
    return left.name == right.name && left.description == right.description &&
           left.parameters_json == right.parameters_json && left.search_text == right.search_text;
}

[[nodiscard]] bool same_route(const ToolRoute& left, const ToolRoute& right) {
    return left.label == right.label && left.slot == right.slot && left.mcp == right.mcp;
}

} // namespace

void ToolRegistry::add(std::size_t slot, const std::vector<CatalogEntry>& entries) {
    std::scoped_lock lock(mutex_);
    ++version_;
    for (const auto& entry : entries) {
        const auto [record, added] = routes_.emplace(entry.spec.name, ToolRoute{entry.label, slot, std::nullopt});
        if (!added) {
            tel::Warn("tools: '{}' is claimed twice — the first slot {} keeps it, slot {} is ignored", entry.spec.name,
                      record->second.slot, slot);
            continue;
        }
        specs_.push_back(entry.spec);
    }
}

McpMergeReport ToolRegistry::replace_mcp(const std::vector<McpToolEntry>& entries) {
    std::scoped_lock lock(mutex_);
    std::vector<core::ToolSpec> next_specs;
    std::unordered_map<std::string, ToolRoute> next_routes;
    next_specs.reserve(specs_.size() + entries.size());
    next_routes.reserve(routes_.size() + entries.size());
    /* The local tools stay in their registration order; every old MCP route is dropped first, so a server that went
       down removes its own tools and nothing another server registered. */
    for (const auto& spec : specs_) {
        const auto route = routes_.find(spec.name);
        if (route == routes_.end() || route->second.mcp.has_value()) continue;
        next_specs.push_back(spec);
        next_routes.emplace(spec.name, route->second);
    }
    McpMergeReport report;
    for (const auto& entry : entries) {
        if (next_routes.contains(entry.spec.name)) {
            tel::Warn("tools: '{}' is already registered — the MCP server {} is ignored", entry.spec.name,
                      entry.route.server);
            ++report.rejected_name;
            continue;
        }
        if (report.accepted >= kMaxMcpTools || next_specs.size() >= kMaxCatalogTools) {
            ++report.rejected_bound;
            continue;
        }
        next_routes.emplace(entry.spec.name, ToolRoute{core::ToolName::mcp, 0, entry.route});
        next_specs.push_back(entry.spec);
        ++report.accepted;
    }
    bool changed = next_specs.size() != specs_.size() || next_routes.size() != routes_.size();
    if (!changed) {
        for (std::size_t index = 0; index < next_specs.size(); ++index) {
            if (!same_spec(next_specs.at(index), specs_.at(index))) {
                changed = true;
                break;
            }
        }
    }
    if (!changed) {
        for (const auto& [name, route] : next_routes) {
            const auto current = routes_.find(name);
            if (current == routes_.end() || !same_route(route, current->second)) {
                changed = true;
                break;
            }
        }
    }
    if (!changed) return report;
    specs_ = std::move(next_specs);
    routes_ = std::move(next_routes);
    ++version_;
    return report;
}

std::optional<ToolRoute> ToolRegistry::route_of(const std::string& name) const {
    std::scoped_lock lock(mutex_);
    const auto record = routes_.find(name);
    if (record == routes_.end()) return std::nullopt;
    return record->second;
}

core::ToolName ToolRegistry::label_of(const std::string& name) const {
    std::scoped_lock lock(mutex_);
    const auto record = routes_.find(name);
    return record == routes_.end() ? core::ToolName::unknown : record->second.label;
}

core::ToolCatalog ToolRegistry::catalog() const {
    std::scoped_lock lock(mutex_);
    return core::ToolCatalog{version_, specs_};
}

} // namespace aw::smlq_sfw::tools
