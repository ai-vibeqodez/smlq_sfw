/** @file telemetry.hpp A telemetry that records what a case asserts: the tool labels, the outcomes and the latencies */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_TELEMETRY_HPP
#define TOOLS_TESTS_FAKES_TELEMETRY_HPP

/* The tools domain reports three things about a call, and a case pins each by the bounded label — the enum, never a
   name the model wrote. Everything else `ITelemetry` offers is the base class's no-op. */

#include "core/telemetry/itelemetry.hpp"

#include <chrono>
#include <cstddef>
#include <utility>
#include <vector>

namespace tools_test {

struct RecordingTelemetry final : aw::smlq_sfw::core::ITelemetry {
    std::vector<std::pair<aw::smlq_sfw::core::ToolName, aw::smlq_sfw::core::ToolStatus>> calls;
    std::vector<aw::smlq_sfw::core::ToolName> observed;
    std::vector<aw::smlq_sfw::core::ToolName> scope_refused;
    std::vector<aw::smlq_sfw::core::McpToolRejectReason> mcp_rejected;
    std::size_t mcp_discovered = 0;

    void tool_call(aw::smlq_sfw::core::ToolName tool, aw::smlq_sfw::core::ToolStatus status) override {
        calls.emplace_back(tool, status);
    }

    void observe_tool_execution(aw::smlq_sfw::core::ToolName tool, std::chrono::duration<double>) override {
        observed.push_back(tool);
    }

    void tool_scope_refused(aw::smlq_sfw::core::ToolName tool) override { scope_refused.push_back(tool); }

    void set_mcp_tools_discovered(std::size_t tools) override { mcp_discovered = tools; }

    void mcp_tool_rejected(aw::smlq_sfw::core::McpToolRejectReason reason) override { mcp_rejected.push_back(reason); }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_TELEMETRY_HPP
