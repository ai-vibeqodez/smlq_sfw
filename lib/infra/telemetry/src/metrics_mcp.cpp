/** @file metrics_mcp.cpp The MCP families — the configured servers by transport and state, one tool call's outcome
    and its time — built into the registry metrics.cpp creates */

/* Split from metrics.cpp by the 500-line ceiling, as metrics_web.cpp was: the families one feature reports are one
   responsibility, apart from the server and from the calls a domain makes. */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <vector>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_mcp_families(Impl& impl) {
    /* One server count per transport and state: every series exists before the first server answers, so a failed
       server is a count on a dashboard and not an absence. The server's name is a log field only. */
    auto& servers = prometheus::BuildGauge()
                        .Name("mcp_servers_total")
                        .Help("Configured MCP servers by transport and current state: connected, failed or disabled")
                        .Register(*impl.registry);
    for (const auto transport : kMcpTransports) {
        for (const auto state : kMcpServerStates) {
            impl.mcp_servers.at(static_cast<std::size_t>(transport)).at(static_cast<std::size_t>(state)) =
                &servers.Add({{"transport", label(transport)}, {"status", label(state)}});
        }
    }
    /* One tool call, one outcome: the four exist before the first call, and an answer the server marked as an error
       result is still `ok` — the call itself answered. */
    auto& calls = prometheus::BuildCounter()
                      .Name("mcp_tool_calls_total")
                      .Help("MCP tool calls by outcome: ok, error, timeout or unknown_tool")
                      .Register(*impl.registry);
    for (const auto status : kMcpCallStatuses) {
        impl.mcp_tool_calls.at(static_cast<std::size_t>(status)) = &calls.Add({{"status", label(status)}});
    }
    /* The call's time: a tool call is one bounded request, its default deadline ten seconds, so the tool-call
       buckets' top bound is that deadline and a call cut by it is the +Inf edge rather than another number. */
    impl.mcp_tool_latency = &prometheus::BuildHistogram()
                                 .Name("mcp_tool_latency_seconds")
                                 .Help("Time of one MCP tool call from its request to the server's answer or failure")
                                 .Register(*impl.registry)
                                 .Add({}, std::vector<double>(kToolCallBuckets.begin(), kToolCallBuckets.end()));
    /* The catalog's half: the MCP tools in it now, and one counter per reason a listed tool was refused. Both exist
       at zero before the first server answers; neither names a server or a tool. */
    impl.mcp_tools_discovered = &prometheus::BuildGauge()
                                     .Name("mcp_tools_discovered")
                                     .Help("MCP tools in the tool catalog now, after the last refresh")
                                     .Register(*impl.registry)
                                     .Add({});
    auto& rejected = prometheus::BuildCounter()
                         .Name("mcp_tools_rejected_total")
                         .Help("Listed MCP tools the catalog refused, by reason: name, schema or bound")
                         .Register(*impl.registry);
    for (const auto reason : kMcpToolRejectReasons) {
        impl.mcp_tools_rejected.at(static_cast<std::size_t>(reason)) = &rejected.Add({{"reason", label(reason)}});
    }
}

} // namespace aw::smlq_sfw::telemetry
