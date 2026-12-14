/** @file http_server_transport.hpp HttpServerTransport — the HTTP/SSE half of ServerTransport over infra/http */

#ifndef INFRA_MCP_SRC_HTTP_HTTP_SERVER_TRANSPORT_HPP
#define INFRA_MCP_SRC_HTTP_HTTP_SERVER_TRANSPORT_HPP

/* One configured HTTP server's transport: the exchange of task 138 with its own headers and bounds, over the HTTP
   transport the client owns. It starts nothing and stops nothing, so stop() is a no-op. */

#include "core/mcp/mcp.hpp"
#include "transport.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <nlohmann/json.hpp>
#include <string_view>

namespace aw::smlq_sfw::infra::http {
class IHttpTransport;
} // namespace aw::smlq_sfw::infra::http

namespace aw::smlq_sfw::infra::mcp {

class HttpServerTransport final : public ServerTransport {
public:
    HttpServerTransport(core::McpServerConfig server, http::IHttpTransport& transport, std::size_t max_body_bytes);

    [[nodiscard]] std::expected<nlohmann::json, core::Error> request(std::int64_t id, std::string_view method,
                                                                     const nlohmann::json& params,
                                                                     std::chrono::milliseconds timeout) override;
    [[nodiscard]] std::expected<void, core::Error> notify(std::string_view method,
                                                          std::chrono::milliseconds timeout) override;
    void stop() override;

private:
    core::McpServerConfig server_;
    http::IHttpTransport& transport_;
    std::size_t max_body_bytes_;
};

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_SRC_HTTP_HTTP_SERVER_TRANSPORT_HPP
