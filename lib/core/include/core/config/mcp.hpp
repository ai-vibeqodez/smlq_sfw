/** @file mcp.hpp McpConfig — whether MCP servers contribute tools, and the servers the operator configured */

#ifndef CORE_CONFIG_MCP_HPP
#define CORE_CONFIG_MCP_HPP

/* The MCP phase's settings (docs/CONFIGURATION.md § Keys, the mcp rows). `enabled` false is the documented "no
   MCP": no client is built, so no configured server is ever contacted. A server names itself uniquely, is reached by
   one of the two transports this build speaks — `http` with an endpoint and headers, `stdio` with a command, its
   args and its env — and every header and env value is a secret that is wiped with the rest of the configuration.
   The two timeouts are seconds. */

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace aw::smlq_sfw::core {

struct McpServerSettings {
    std::string name;
    /* The transport this build speaks: `http` or `stdio`. */
    std::string transport = "http";
    /* The JSON-RPC endpoint of an `http` server: an `http://` or `https://` URL with a host. */
    std::string endpoint;
    /* The program of a `stdio` server, resolved through PATH, never through a shell. */
    std::string command;
    /* Its arguments, passed verbatim: one argument each, none split by a shell. */
    std::vector<std::string> args;
    /* Its environment: the configured values plus PATH, never the parent's other variables; the values are secrets,
       never logged, never part of a metric or an error message. */
    std::map<std::string, std::string> env;
    /* Sent as `Name: value` with every request of an `http` server: secrets, never logged, never part of a metric or
       an error message. */
    std::map<std::string, std::string> headers;
    /* One connection's window, 1..60 seconds. */
    std::uint32_t connect_timeout_sec = 2;
    /* One tool call's whole time, 1..600 seconds. */
    std::uint32_t call_timeout_sec = 10;

    /* The reload's diff compares the two servers lists as one key, `mcp.servers`, so an entry is compared field by
       field: a changed header value is a change of the array, named without the value. */
    [[nodiscard]] friend bool operator==(const McpServerSettings&, const McpServerSettings&) = default;
};

struct McpConfig {
    bool enabled = false;
    std::vector<McpServerSettings> servers;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_MCP_HPP
