/** @file metrics_mcp_test.cpp The MCP families: every series exists at zero before the first server answers, the
    server counts move per transport and state, and one call moves exactly its outcome and its time */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("telemetry: mcp servers and tool calls are counted by bounded labels only", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    SECTION("every series exists at zero before the first MCP server answers") {
        const auto text = telemetry.render();
        for (const char* transport : {"http", "stdio"}) {
            for (const char* state : {"connected", "failed", "disabled"}) {
                REQUIRE(has(text, std::string{R"(mcp_servers_total{status=")"} + state + R"(",transport=")" +
                                      transport + R"("} 0)"));
            }
        }
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="error"} 0)"));
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="timeout"} 0)"));
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="unknown_tool"} 0)"));
        REQUIRE(has(text, "mcp_tool_latency_seconds_count 0"));
        /* The call is bounded by its default ten-second deadline, so the top bucket is that bound. */
        REQUIRE(has(text, R"(mcp_tool_latency_seconds_bucket{le="10"} 0)"));
        REQUIRE(has(text, R"(mcp_tool_latency_seconds_bucket{le="+Inf"} 0)"));
        REQUIRE(has(text, "mcp_tools_discovered 0"));
        for (const char* reason : {"name", "schema", "bound"}) {
            REQUIRE(has(text, std::string{R"(mcp_tools_rejected_total{reason=")"} + reason + R"("} 0)"));
        }
    }

    SECTION("a server count, a call outcome and a call time each move their own series") {
        telemetry.set_mcp_servers(core::McpTransport::http, core::McpServerState::connected, 2);
        telemetry.set_mcp_servers(core::McpTransport::http, core::McpServerState::failed, 1);
        telemetry.set_mcp_servers(core::McpTransport::stdio, core::McpServerState::disabled, 3);
        telemetry.mcp_tool_call(core::McpCallStatus::ok);
        telemetry.mcp_tool_call(core::McpCallStatus::timeout);
        telemetry.observe_mcp_tool_latency(std::chrono::duration<double>(0.25));
        telemetry.set_mcp_tools_discovered(3);
        telemetry.mcp_tool_rejected(core::McpToolRejectReason::name);
        telemetry.mcp_tool_rejected(core::McpToolRejectReason::schema);
        telemetry.mcp_tool_rejected(core::McpToolRejectReason::schema);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(mcp_servers_total{status="connected",transport="http"} 2)"));
        REQUIRE(has(text, R"(mcp_servers_total{status="failed",transport="http"} 1)"));
        REQUIRE(has(text, R"(mcp_servers_total{status="disabled",transport="stdio"} 3)"));
        /* A count this call did not name keeps its previous value. */
        REQUIRE(has(text, R"(mcp_servers_total{status="disabled",transport="http"} 0)"));
        REQUIRE(has(text, R"(mcp_servers_total{status="connected",transport="stdio"} 0)"));
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="timeout"} 1)"));
        REQUIRE(has(text, R"(mcp_tool_calls_total{status="error"} 0)"));
        REQUIRE(has(text, "mcp_tool_latency_seconds_count 1"));
        REQUIRE(has(text, "mcp_tool_latency_seconds_sum 0.25"));
        REQUIRE(has(text, "mcp_tools_discovered 3"));
        REQUIRE(has(text, R"(mcp_tools_rejected_total{reason="name"} 1)"));
        REQUIRE(has(text, R"(mcp_tools_rejected_total{reason="schema"} 2)"));
        REQUIRE(has(text, R"(mcp_tools_rejected_total{reason="bound"} 0)"));
    }
}
