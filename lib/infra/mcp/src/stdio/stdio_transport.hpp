/** @file stdio_transport.hpp StdioTransport — one MCP server's child process, newline-delimited JSON-RPC over its
    pipes */

#ifndef INFRA_MCP_SRC_STDIO_STDIO_TRANSPORT_HPP
#define INFRA_MCP_SRC_STDIO_STDIO_TRANSPORT_HPP

/* One configured stdio server: a child started on the first request, one reader thread delivering the response to the
   request waiting for it, a writer under a mutex, and a restart window of one minute after a child that ends or
   closes its stdout. The reader thread is the transport's own, never the aw::tpl pool. Nothing is logged here: the
   client's one Warn names the server and the code. */

#include "core/mcp/mcp.hpp"
#include "mcp/mcp_client.hpp"
#include "transport.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::infra::mcp {

/* Whether a response line is the late answer to a request that no longer waits. Ids rise from the client's one counter
   and a transport serves one request at a time, so a response id below the pending request's belongs to a request that
   already timed out; the same id is the answer, and a higher one is left for the codec to refuse. */
[[nodiscard]] bool is_stale_response(std::int64_t response_id, std::int64_t pending_id);

class StdioTransport final : public ServerTransport {
public:
    StdioTransport(core::McpServerConfig server, ChildFactory factory, std::chrono::milliseconds list_timeout,
                   std::size_t max_body_bytes, McpClient::steady_clock_fn clock);
    ~StdioTransport() override;
    StdioTransport(const StdioTransport&) = delete;
    StdioTransport& operator=(const StdioTransport&) = delete;

    [[nodiscard]] std::expected<nlohmann::json, core::Error> request(std::int64_t id, std::string_view method,
                                                                     const nlohmann::json& params,
                                                                     std::chrono::milliseconds timeout) override;
    [[nodiscard]] std::expected<void, core::Error> notify(std::string_view method,
                                                          std::chrono::milliseconds timeout) override;
    void stop() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_SRC_STDIO_STDIO_TRANSPORT_HPP
