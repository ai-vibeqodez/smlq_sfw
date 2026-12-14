/** @file exchange.hpp One JSON-RPC exchange over the shared HTTP transport: the POST with the server's headers, the
    status and media-type checks, and the result the codec reads; the failure codes are the MCP client's */

#ifndef INFRA_MCP_HTTP_EXCHANGE_HPP
#define INFRA_MCP_HTTP_EXCHANGE_HPP

/* The MCP HTTP transport's one request and one notification, on the transport's blocking call: the server's
   configured headers, a 1 MiB body ceiling, the connect timeout and the caller's deadline. A failure carries an
   `mcp_*` code — `mcp_timeout` for a deadline, `mcp_unavailable` for no response or a status outside 2xx,
   `mcp_protocol_error` for an answer the codec cannot read — and its message never carries a header, an argument or a
   result. */

#include "core/error.hpp"
#include "core/mcp/mcp.hpp"
#include "http/http_transport.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace aw::smlq_sfw::infra::mcp {

/* One request: the body is the JSON-RPC request with `id` and `method`, the answer's `result` out of a JSON or an
   event-stream body. */
[[nodiscard]] std::expected<nlohmann::json, core::Error>
exchange_request(const core::McpServerConfig& server, http::IHttpTransport& transport, std::int64_t id,
                 std::string_view method, const nlohmann::json& params, std::chrono::milliseconds timeout,
                 std::size_t max_body_bytes);

/* One notification (`notifications/initialized`): posted with the same headers and bounds, and only its status is
   read — the protocol names no answer. */
[[nodiscard]] std::expected<void, core::Error> exchange_notify(const core::McpServerConfig& server,
                                                               http::IHttpTransport& transport, std::string_view method,
                                                               std::chrono::milliseconds timeout,
                                                               std::size_t max_body_bytes);

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_HTTP_EXCHANGE_HPP
