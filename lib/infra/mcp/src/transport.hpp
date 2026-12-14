/** @file transport.hpp ServerTransport — one configured MCP server's request and notification, whichever transport
    reaches it */

#ifndef INFRA_MCP_SRC_TRANSPORT_HPP
#define INFRA_MCP_SRC_TRANSPORT_HPP

/* The seam between the client's initialize/list/call sequence and how one server is reached: the HTTP exchange of
   task 138 and the stdio child of task 139 both implement it. A failure carries an `mcp_*` code; a transport logs
   nothing, so the client's one Warn names the server. */

#include "core/error.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <string_view>

namespace aw::smlq_sfw::infra::mcp {

class ServerTransport {
public:
    virtual ~ServerTransport() = default;
    ServerTransport(const ServerTransport&) = delete;
    ServerTransport& operator=(const ServerTransport&) = delete;

    /* One request answered by the response whose id is `id`; `timeout` bounds the whole exchange. */
    [[nodiscard]] virtual std::expected<nlohmann::json, core::Error> request(std::int64_t id, std::string_view method,
                                                                             const nlohmann::json& params,
                                                                             std::chrono::milliseconds timeout) = 0;

    /* One notification (`notifications/initialized`): no response is awaited. */
    [[nodiscard]] virtual std::expected<void, core::Error> notify(std::string_view method,
                                                                  std::chrono::milliseconds timeout) = 0;

    /* Ends what the transport owns — a stdio server's child is terminated and reaped here — and is idempotent. */
    virtual void stop() = 0;

protected:
    ServerTransport() = default;
};

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_SRC_TRANSPORT_HPP
