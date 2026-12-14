/** @file mcp_client.hpp McpClient — core::IMcpClient over the shared HTTP transport: JSON-RPC 2.0 initialize,
    tools/list and tools/call, a JSON or SSE answer, one worker thread */

#ifndef INFRA_MCP_MCP_CLIENT_HPP
#define INFRA_MCP_MCP_CLIENT_HPP

/* The MCP phase's HTTP adapter (docs/DOMAIN_BOUNDARIES.md § The tool contract crosses as a query): each configured
   server's JSON-RPC sequence — initialize, notifications/initialized, then tools/list or tools/call — over the
   blocking call of infra/http. One worker thread serializes every exchange, so a list and a call never interleave.
   A server that cannot be reached is one Warn and a failed answer: nothing fails the process, the channel or a reply.
   No header value, argument or result is ever logged, put in an Error message or made a metric label. */

#include "core/mcp/mcp.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::http {
class IHttpTransport;
} // namespace aw::smlq_sfw::infra::http

namespace aw::smlq_sfw::infra::mcp {

/* The ceiling on one answer, after decompression: the transport stops reading past it and reports the answer as a
   protocol failure. */
inline constexpr std::size_t kMaxMcpBodyBytes = std::size_t{1} << 20U;

/* What one client is built from: the servers, whether MCP is on at all, and the client's own bounds. `enabled` is
   `mcp.enabled`: a disabled client reports its servers `disabled` and answers every call with `mcp_unavailable`
   without a request. `list_timeout` is the initialize/list bound; a call is bounded by its server's `call_timeout`. */
struct McpClientOptions {
    std::vector<core::McpServerConfig> servers;
    bool enabled = true;
    std::chrono::milliseconds list_timeout{5000};
    std::size_t max_body_bytes = kMaxMcpBodyBytes;
};

class McpClient final : public core::IMcpClient {
public:
    /* The steady clock the call latency is measured on; the composition root passes the real one. */
    using steady_clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    /* `transport` is used from the client's own worker thread only. A configured server's headers are copied into the
       client and wiped by its destructor, as the configuration's own copy is wiped by app::wipe_config_secrets. */
    McpClient(std::shared_ptr<http::IHttpTransport> transport, McpClientOptions options,
              std::shared_ptr<core::ITelemetry> telemetry, steady_clock_fn clock);
    ~McpClient() override;
    McpClient(const McpClient&) = delete;
    McpClient& operator=(const McpClient&) = delete;

    [[nodiscard]] std::vector<core::McpServerStatus> servers() const override;
    /* The tools one configured server lists. A server that cannot initialize or list is `mcp_unavailable` and one
       Warn names it; a successful list bumps the server's revision when the tools changed. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::McpToolSpec>, core::Error>>
    list_tools(std::string server) override;
    /* One tool call: the arguments are the model's JSON object, a tool the last list did not name is
       `mcp_tool_unknown` before any request, and the call's deadline is the server's `call_timeout`. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::McpToolResult, core::Error>>
    call_tool(std::string server, std::string tool, std::string arguments_json) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_MCP_CLIENT_HPP
