/** @file exchange.cpp The POST, the status and media-type checks and the codec call: a JSON body is the answer to the
    request whose id it carries, an event stream is read for the same response, and every other answer is a failure
    with an `mcp_*` code and a fixed message */

#include "exchange.hpp"

#include "../json_rpc/codec.hpp"

#include <fmt/core.h>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::mcp {

namespace {

/* One POST with the server's own headers, the media type its transport adds, and the client's Accept. The
   configured headers go first and Accept last, so the client's requirement holds whatever the operator wrote. */
[[nodiscard]] http::HttpRequest make_request(const core::McpServerConfig& server, std::string body,
                                             std::chrono::milliseconds timeout, std::size_t max_body_bytes) {
    http::HttpRequest request;
    request.url = server.endpoint;
    request.body = std::move(body);
    request.content_type = "application/json";
    request.headers.reserve(server.headers.size() + 1U);
    for (const auto& [name, value] : server.headers) {
        request.headers.push_back(fmt::format("{}: {}", name, value));
    }
    request.headers.emplace_back("Accept: application/json, text/event-stream");
    request.connect_timeout = server.connect_timeout;
    request.total_timeout = timeout;
    request.max_body_bytes = max_body_bytes;
    return request;
}

/* The transport's failure in MCP's vocabulary: a deadline is `mcp_timeout`, an answer over the body ceiling is a
   protocol failure, and everything else — no response, a reset, a refused option — is `mcp_unavailable`. The
   transport's own message names no URL, header or body. */
[[nodiscard]] core::Error transport_failure(const core::Error& error, std::size_t max_body_bytes) {
    if (error.code == core::ErrorCode::http_timeout) return core::Error{core::ErrorCode::mcp_timeout, error.message};
    if (error.code == core::ErrorCode::http_body_too_large) {
        return core::Error{core::ErrorCode::mcp_protocol_error,
                           fmt::format("the answer crossed the {}-byte body ceiling", max_body_bytes)};
    }
    return core::Error{core::ErrorCode::mcp_unavailable, error.message};
}

[[nodiscard]] std::expected<void, core::Error> check_status(const http::HttpResponse& response) {
    if (response.status >= 200 && response.status < 300) return {};
    return std::unexpected(
        core::Error{core::ErrorCode::mcp_unavailable, fmt::format("the server answered HTTP {}", response.status)});
}

} // namespace

std::expected<nlohmann::json, core::Error> exchange_request(const core::McpServerConfig& server,
                                                            http::IHttpTransport& transport, std::int64_t id,
                                                            std::string_view method, const nlohmann::json& params,
                                                            std::chrono::milliseconds timeout,
                                                            std::size_t max_body_bytes) {
    auto response = transport.post(make_request(server, request_message(id, method, params), timeout, max_body_bytes));
    if (!response) return std::unexpected(transport_failure(response.error(), max_body_bytes));
    if (auto status = check_status(*response); !status) return std::unexpected(std::move(status.error()));

    const auto type = media_type(response->content_type);
    if (type == "application/json") return parse_json_result(response->body, id);
    if (type == "text/event-stream") return parse_sse_result(response->body, id);
    return std::unexpected(core::Error{core::ErrorCode::mcp_protocol_error,
                                       "the answer's content type is neither application/json nor an event stream"});
}

std::expected<void, core::Error> exchange_notify(const core::McpServerConfig& server, http::IHttpTransport& transport,
                                                 std::string_view method, std::chrono::milliseconds timeout,
                                                 std::size_t max_body_bytes) {
    auto response = transport.post(make_request(server, notification_message(method), timeout, max_body_bytes));
    if (!response) return std::unexpected(transport_failure(response.error(), max_body_bytes));
    return check_status(*response);
}

} // namespace aw::smlq_sfw::infra::mcp
