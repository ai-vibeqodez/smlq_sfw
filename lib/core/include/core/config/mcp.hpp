/** @file mcp.hpp McpConfig — whether MCP servers contribute tools, and the servers the operator configured */

#ifndef CORE_CONFIG_MCP_HPP
#define CORE_CONFIG_MCP_HPP

/* The MCP phase's settings (docs/CONFIGURATION.md § Keys, the mcp rows). `enabled` false is the documented "no
   MCP": no client is built, so no configured server is ever contacted. A server names itself uniquely, is reached by
   its transport (`http` in this build), and carries the headers sent with every request — secrets that are wiped with
   the rest of the configuration. The two timeouts are seconds. */

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace aw::smlq_sfw::core {

struct McpServerSettings {
    std::string name;
    /* The transport this build speaks: `http` (task 139 adds `stdio`). */
    std::string transport = "http";
    /* The JSON-RPC endpoint: an `http://` or `https://` URL with a host. */
    std::string endpoint;
    /* Sent as `Name: value` with every request: secrets, never logged, never part of a metric or an error message. */
    std::map<std::string, std::string> headers;
    /* One connection's window, 1..60 seconds. */
    std::uint32_t connect_timeout_sec = 2;
    /* One tool call's whole time, 1..600 seconds. */
    std::uint32_t call_timeout_sec = 10;
};

struct McpConfig {
    bool enabled = false;
    std::vector<McpServerSettings> servers;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_MCP_HPP
