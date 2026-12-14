/** @file mcp.cpp The mcp section: its field map and key table, the per-server unknown-key and integer checks by index,
    and the rules validate_config() reports for a name, transport, endpoint, headers and the two timeouts */

#include "core/config/mcp.hpp"

#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(McpServerSettings, name, transport, endpoint, headers,
                                                connect_timeout_sec, call_timeout_sec)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(McpConfig, enabled, servers)

namespace {

constexpr auto kMcpKeys = std::to_array<std::string_view>({"enabled", "servers"});
constexpr auto kMcpServerKeys = std::to_array<std::string_view>(
    {"name", "transport", "endpoint", "headers", "connect_timeout_sec", "call_timeout_sec"});
/* The two per-server bounds: a connection window of at most a minute, a tool call of at most ten. */
constexpr auto kMcpServerIntegers = std::to_array<config_detail::IntegralField>(
    {{.path = "/connect_timeout_sec", .min = 1, .max = 60}, {.path = "/call_timeout_sec", .min = 1, .max = 600}});

/* An endpoint this build can POST to: http:// or https://, an authority with no userinfo, and no whitespace or
   control byte. The path and query are the server's own. The message never echoes the text: a URL may carry a
   credential. */
[[nodiscard]] bool valid_endpoint(std::string_view endpoint) {
    if (endpoint.empty() || config_detail::has_control_byte(endpoint)) return false;
    if (std::ranges::any_of(endpoint, [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; })) {
        return false;
    }
    std::string_view rest;
    if (endpoint.starts_with("http://")) {
        rest = endpoint.substr(7);
    } else if (endpoint.starts_with("https://")) {
        rest = endpoint.substr(8);
    } else {
        return false;
    }
    const auto authority = rest.substr(0, rest.find_first_of("/?#"));
    return !authority.empty() && !authority.contains('@');
}

/* A header line the transport can send: a non-empty token, no colon, no whitespace or control byte, and a value
   with no control byte; a newline in either would forge a second header or a second log line. */
[[nodiscard]] bool valid_headers(const std::map<std::string, std::string>& headers) {
    for (const auto& [name, value] : headers) {
        if (name.empty() || config_detail::has_control_byte(name) || config_detail::has_control_byte(value)) {
            return false;
        }
        if (name.contains(':') || std::ranges::any_of(name, [](char c) {
                const auto byte = static_cast<unsigned char>(c);
                return byte <= 0x20U || byte >= 0x7fU;
            })) {
            return false;
        }
    }
    return true;
}

} // namespace

namespace config_detail {

std::expected<McpConfig, std::string> parse_mcp(const nlohmann::json& doc) {
    const auto section = doc.find("mcp");
    if (section == doc.end()) return McpConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "mcp.", kMcpKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        /* Each server is checked while the document is still JSON, so the message names the key with its index and
           the decoder never sees a fractional timeout or a key this build does not read. */
        const auto* servers = value_at(*section, "/servers");
        if (servers != nullptr && servers->is_array()) {
            for (std::size_t index = 0; index < servers->size(); ++index) {
                const auto& entry = servers->at(index);
                if (!entry.is_object()) continue;
                const auto prefix = fmt::format("mcp.servers[{}].", index);
                if (auto unknown = first_unknown_key(entry, prefix, kMcpServerKeys); !unknown.empty()) {
                    return std::unexpected(fmt::format("unknown key '{}'", unknown));
                }
                if (auto bad = first_bad_integer(entry, prefix, kMcpServerIntegers); !bad.empty()) {
                    return std::unexpected(std::move(bad));
                }
            }
        }
    }
    return decode<McpConfig>(*section);
}

std::string validate_mcp(const McpConfig& cfg) {
    for (std::size_t index = 0; index < cfg.servers.size(); ++index) {
        const auto& server = cfg.servers.at(index);
        const auto prefix = fmt::format("mcp.servers[{}]", index);
        if (server.name.empty() || config_detail::has_control_byte(server.name)) {
            return fmt::format("{}.name must be non-empty and carry no control byte", prefix);
        }
        for (std::size_t earlier = 0; earlier < index; ++earlier) {
            if (cfg.servers.at(earlier).name == server.name) {
                return fmt::format("{}.name is not unique", prefix);
            }
        }
        if (server.transport != "http") return fmt::format("{}.transport must be \"http\"", prefix);
        if (!valid_endpoint(server.endpoint)) {
            return fmt::format("{}.endpoint must be an http:// or https:// URL with a host, no userinfo, whitespace "
                               "or control bytes",
                               prefix);
        }
        if (!valid_headers(server.headers)) {
            return fmt::format("{}.headers carries an invalid header name or value", prefix);
        }
        if (server.connect_timeout_sec < 1 || server.connect_timeout_sec > 60) {
            return fmt::format("{}.connect_timeout_sec must be between 1 and 60", prefix);
        }
        if (server.call_timeout_sec < 1 || server.call_timeout_sec > 600) {
            return fmt::format("{}.call_timeout_sec must be between 1 and 600", prefix);
        }
    }
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
