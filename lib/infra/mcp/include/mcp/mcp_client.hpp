/** @file mcp_client.hpp McpClient — core::IMcpClient over the shared HTTP transport or a child process: JSON-RPC 2.0
    initialize, tools/list and tools/call, one request thread per configured server */

#ifndef INFRA_MCP_MCP_CLIENT_HPP
#define INFRA_MCP_MCP_CLIENT_HPP

/* The MCP phase's adapter (docs/DOMAIN_BOUNDARIES.md § The tool contract crosses as a query): each configured
   server's JSON-RPC sequence — initialize, notifications/initialized, then tools/list or tools/call — over the
   blocking call of infra/http or an HTTP/SSE body, or over a child process's pipes (the stdio transport). One request
   thread per configured server serializes that server's exchanges, so its list and its call never interleave, while
   different servers proceed together: a server that hangs holds up only its own requests. A disabled client and a name
   no configuration carries are refused before any request thread is asked. A server that cannot be reached is one Warn
   and a failed answer: nothing fails the process, the channel or a reply. No header value, env value, argument or
   result is ever logged, put in an Error message or made a metric label. */

#include "core/mcp/mcp.hpp"
#include "core/telemetry/itelemetry.hpp"

#include "platform/child_process.hpp"

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <map>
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

/* How one stdio server's child process is started: the argument vector and the server's configured environment, with
   PATH added by the platform. The tests inject a scripted one, so nothing in the domain layer spawns a real child;
   empty uses `platform::spawn_process`. */
using ChildFactory = std::function<std::unique_ptr<platform::ChildProcess>(std::vector<std::string> argv,
                                                                           std::map<std::string, std::string> env)>;

/* What one client is built from: the servers, whether MCP is on at all, and the client's own bounds. `enabled` is
   `mcp.enabled`: a disabled client reports its servers `disabled` and answers every call with `mcp_unavailable`
   without a request. `list_timeout` is the initialize/list bound; a call is bounded by its server's `call_timeout`. */
struct McpClientOptions {
    std::vector<core::McpServerConfig> servers;
    bool enabled = true;
    std::chrono::milliseconds list_timeout{5000};
    std::size_t max_body_bytes = kMaxMcpBodyBytes;
    ChildFactory child_factory;
};

class McpClient final : public core::IMcpClient {
public:
    /* The steady clock the call latency is measured on; the composition root passes the real one. */
    using steady_clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    /* `transport` is used from the client's own request threads only, one per configured server, and keeps its state
       per call. A configured server's headers are copied into the client and wiped by its destructor, as the
       configuration's own copy is wiped by app::wipe_config_secrets. */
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

    /* Ends every child the client started and joins its request threads, idempotent: the app calls it once Brain's
       lane has stopped, so no tool call is in flight and no child outlives the run. The configured header and env
       copies are wiped here. */
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_MCP_CLIENT_HPP
