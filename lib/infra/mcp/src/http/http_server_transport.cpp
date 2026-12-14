/** @file http_server_transport.cpp HttpServerTransport — each request and notification through the task 138 HTTP
    exchange, with the server's configured headers and the client's body ceiling */

#include "http/http_server_transport.hpp"

#include "http/exchange.hpp"

#include "platform/secret_string.hpp"

#include <utility>

namespace aw::smlq_sfw::infra::mcp {

HttpServerTransport::HttpServerTransport(core::McpServerConfig server, http::IHttpTransport& transport,
                                         std::size_t max_body_bytes)
    : server_(std::move(server)),
      transport_(transport),
      max_body_bytes_(max_body_bytes) {}

std::expected<nlohmann::json, core::Error> HttpServerTransport::request(std::int64_t id, std::string_view method,
                                                                        const nlohmann::json& params,
                                                                        std::chrono::milliseconds timeout) {
    return exchange_request(server_, transport_, id, method, params, timeout, max_body_bytes_);
}

std::expected<void, core::Error> HttpServerTransport::notify(std::string_view method,
                                                             std::chrono::milliseconds timeout) {
    return exchange_notify(server_, transport_, method, timeout, max_body_bytes_);
}

void HttpServerTransport::stop() {
    for (auto& [name, value] : server_.headers)
        platform::wipe_string(value);
}

} // namespace aw::smlq_sfw::infra::mcp
