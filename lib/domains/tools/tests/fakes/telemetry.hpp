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

    void tool_call(aw::smlq_sfw::core::ToolName tool, aw::smlq_sfw::core::ToolStatus status) override {
        calls.emplace_back(tool, status);
    }

    void observe_tool_execution(aw::smlq_sfw::core::ToolName tool, std::chrono::duration<double>) override {
        observed.push_back(tool);
    }

    void tool_scope_refused(aw::smlq_sfw::core::ToolName tool) override { scope_refused.push_back(tool); }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_TELEMETRY_HPP
