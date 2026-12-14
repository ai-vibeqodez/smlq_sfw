/** @file mcp.hpp IMcpClient and the MCP value types — configured servers' tools as a query on an injected interface;
    no HTTP, stdio or JSON-RPC type is part of the contract */

#ifndef CORE_MCP_MCP_HPP
#define CORE_MCP_MCP_HPP

/* The MCP contract: an owner-configured server is reached through IMcpClient, which lists its tools and calls one; the
   adapter in infra/mcp speaks JSON-RPC over the shared HTTP transport or a child process, and the tools domain merges
   what it lists into the catalog. Brain sees a tool name and nothing of MCP. */

#include "core/error.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::core {

/* How a configured server is reached: `http` is a JSON-RPC POST to its endpoint (the transport task 138 implements);
   `stdio` is a child process whose pipes carry the same JSON-RPC (task 139). A value this build cannot speak is a
   configuration error, never a silent fallback to the other. */
enum class McpTransport : std::uint8_t { http, stdio };

/* A server's connection state, as `mcp_servers_total{transport,status}` labels it: `connected` once initialize and a
   list answered, `failed` when a call to it could not be answered (and the next call retries), and `disabled` while
   `mcp.enabled` is false — the state of a configured server nothing will ask. */
enum class McpServerState : std::uint8_t { connected, failed, disabled };

/* What became of one tool call, for `mcp_tool_calls_total{status}`: `ok` is an answer from the server (its `isError`
   result included — the call itself answered), `timeout` the call's deadline, `unknown_tool` a tool the server's last
   list did not name, and `error` every other failure. Never the tool's arguments or result. */
enum class McpCallStatus : std::uint8_t { ok, error, timeout, unknown_tool };

/* Why a listed MCP tool never reached the catalog, for `mcp_tools_rejected_total{reason}`: `name` a name that
   normalizes empty or past 64 characters, or one another route already owns; `schema` an input schema that cannot be
   reduced to the model's safe subset or is over 2 KiB; `bound` a tool past the per-server, MCP or catalog cap. The
   server's name and the tool's own text are log fields only, never a label. */
enum class McpToolRejectReason : std::uint8_t { name, schema, bound };

/* One configured MCP server. The transport-specific fields are optional: an HTTP server has `endpoint` and
   `headers`, a stdio server a `command`, its `args` and `env`. A header value and an env value are secrets: the config
   wipe clears the configuration's copies and an adapter that holds a copy clears its own, and none is ever logged,
   formatted into an error or put in a metric. */
struct McpServerConfig {
    std::string name;
    McpTransport transport = McpTransport::http;
    std::string endpoint;
    std::string command;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
    std::map<std::string, std::string> headers;
    std::chrono::milliseconds connect_timeout{2000};
    std::chrono::milliseconds call_timeout{10000};
};

/* One tool a server listed: the remote name, its one-line description and its input schema as the JSON text it
   answered. The tools domain normalizes the name and reduces the schema before the model sees either (task 140). */
struct McpToolSpec {
    std::string name;
    std::string description;
    std::string input_schema_json;
};

/* One tools/call answer: the text content joined in the order the server sent it (one fixed note stands in for a
   content item that is not `type: "text"`), and whether the server marked the answer an error. A protocol failure or
   a deadline is an Error instead — this is a real answer the model reads. */
struct McpToolResult {
    std::string content;
    bool is_error = false;
};

/* One configured server's state and the revision of the tool list it last reported. `revision` starts at 0 and is
   bumped whenever a successful list differs from the one before, which is the signal a catalog holder refreshes on. */
struct McpServerStatus {
    std::string name;
    McpTransport transport = McpTransport::http;
    McpServerState state = McpServerState::disabled;
    std::uint64_t revision = 0;
};

class IMcpClient {
public:
    virtual ~IMcpClient() = default;
    /* Synchronous on purpose: the state the adapter holds right now, read by a catalog refresh. */
    [[nodiscard]] virtual std::vector<McpServerStatus> servers() const = 0;
    /* The tools one configured server lists. A server that cannot initialize or answer its list is `mcp_unavailable`;
       no failure fails the process, the channel or a reply. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<McpToolSpec>, Error>>
    list_tools(std::string server) = 0;
    /* One tool call by the server-visible name; `arguments_json` is the model's JSON object. A server answer is a
       McpToolResult, while `mcp_timeout`, `mcp_protocol_error`, `mcp_tool_unknown` and `mcp_unavailable` are the
       failures a caller may see. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<McpToolResult, Error>>
    call_tool(std::string server, std::string tool, std::string arguments_json) = 0;
};

/* The spelling of a transport in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view mcp_transport_name(McpTransport transport) noexcept {
    switch (transport) {
    case McpTransport::http:
        return "http";
    case McpTransport::stdio:
        return "stdio";
    }
    return "http";
}

/* The spelling of a server state in the metric set and in the log. */
[[nodiscard]] constexpr std::string_view mcp_server_state_name(McpServerState state) noexcept {
    switch (state) {
    case McpServerState::connected:
        return "connected";
    case McpServerState::failed:
        return "failed";
    case McpServerState::disabled:
        return "disabled";
    }
    return "failed";
}

/* The spelling of a call's outcome in the metric set and in the log. */
[[nodiscard]] constexpr std::string_view mcp_call_status_name(McpCallStatus status) noexcept {
    switch (status) {
    case McpCallStatus::ok:
        return "ok";
    case McpCallStatus::error:
        return "error";
    case McpCallStatus::timeout:
        return "timeout";
    case McpCallStatus::unknown_tool:
        return "unknown_tool";
    }
    return "error";
}

/* The spelling of a rejected tool's reason in the metric set and in the log, the one table both use. */
[[nodiscard]] constexpr std::string_view mcp_tool_reject_reason_name(McpToolRejectReason reason) noexcept {
    switch (reason) {
    case McpToolRejectReason::name:
        return "name";
    case McpToolRejectReason::schema:
        return "schema";
    case McpToolRejectReason::bound:
        return "bound";
    }
    return "name";
}

/* The one mapping the call path reports with: the error code to the metric's bounded label. */
[[nodiscard]] constexpr McpCallStatus mcp_call_status(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::success:
        return McpCallStatus::ok;
    case ErrorCode::mcp_timeout:
        return McpCallStatus::timeout;
    case ErrorCode::mcp_tool_unknown:
        return McpCallStatus::unknown_tool;
    default:
        return McpCallStatus::error;
    }
}

} // namespace aw::smlq_sfw::core

#endif // CORE_MCP_MCP_HPP
