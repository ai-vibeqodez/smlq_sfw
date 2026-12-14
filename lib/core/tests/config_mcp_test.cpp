/** @file config_mcp_test.cpp The mcp section's own rules: the off switch, the server list's unique names, the two
    transports this build speaks, the endpoint, command, args, env and header shapes named by index and never echoed,
    the two timeout bounds, and an unknown key by dot path */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <string>
#include <utility>

namespace aw::smlq_sfw::core {

namespace {

/* A document whose `mcp` key is exactly `section`, over valid credentials. */
std::string config_json(const std::string& section) {
    return R"({"mcp":)" + section +
           R"(,"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})";
}

constexpr std::string_view kEndpointRule =
    "must be an http:// or https:// URL with a host, no userinfo, whitespace or control bytes";
constexpr std::string_view kHeaderRule = "carries an invalid header name or value";

} // namespace

/* docs/CONFIGURATION.md § Keys, the `mcp.*` rows: off until the operator turns it on, each server a unique name, the
   `http` transport, its endpoint, its headers and the two timeouts. Every refusal names the setting by its index and
   never the value — a URL may carry a credential and a header value is one. */
TEST_CASE("config: the mcp section is a switch and a list of servers", "[core][config]") {
    const auto* const section =
        R"({"enabled":true,"servers":[
            {"name":"alpha","transport":"http","endpoint":"https://mcp.example.com/mcp?tool=1",
             "headers":{"Authorization":"Bearer secret-token"},"connect_timeout_sec":3,"call_timeout_sec":30},
            {"name":"beta","endpoint":"http://127.0.0.1:8080/mcp"}]})";
    auto named = parse_config(config_json(section));
    const auto why = named ? std::string{} : named.error().message;
    INFO(why);
    REQUIRE(named);
    REQUIRE(named->mcp.enabled);
    REQUIRE(named->mcp.servers.size() == 2);
    REQUIRE(named->mcp.servers.at(0).name == "alpha");
    REQUIRE(named->mcp.servers.at(0).transport == "http");
    REQUIRE(named->mcp.servers.at(0).endpoint == "https://mcp.example.com/mcp?tool=1");
    REQUIRE(named->mcp.servers.at(0).headers.at("Authorization") == "Bearer secret-token");
    REQUIRE(named->mcp.servers.at(0).connect_timeout_sec == 3U);
    REQUIRE(named->mcp.servers.at(0).call_timeout_sec == 30U);
    /* The transport-specific fields are optional and keep the documented defaults. */
    REQUIRE(named->mcp.servers.at(1).transport == "http");
    REQUIRE(named->mcp.servers.at(1).headers.empty());
    REQUIRE(named->mcp.servers.at(1).connect_timeout_sec == 2U);
    REQUIRE(named->mcp.servers.at(1).call_timeout_sec == 10U);

    /* Checked whether or not MCP is enabled: a wrong server is a typo now, not a surprise when it is turned on. */
    auto off =
        parse_config(config_json(R"({"enabled":false,"servers":[{"name":"x","endpoint":"ftp://example.com"}]})"));
    REQUIRE(!off);
    REQUIRE(off.error().code == ErrorCode::config_invalid);
    REQUIRE(off.error().message == fmt::format("mcp.servers[0].endpoint {}", kEndpointRule));

    /* The name is non-empty, carries no control byte and is unique by its index. */
    auto unnamed = parse_config(config_json(R"({"servers":[{"name":"","endpoint":"http://example.com/mcp"}]})"));
    REQUIRE(!unnamed);
    REQUIRE(unnamed.error().message == "mcp.servers[0].name must be non-empty and carry no control byte");
    auto duplicate = parse_config(config_json(
        R"({"servers":[{"name":"a","endpoint":"http://example.com/mcp"},{"name":"a","endpoint":"http://example.com/mcp"}]})"));
    REQUIRE(!duplicate);
    REQUIRE(duplicate.error().message == "mcp.servers[1].name is not unique");

    /* The two transports this build speaks; an unknown one is refused by name. A stdio server carries its command,
       its args and its env, and no endpoint. */
    auto stdio = parse_config(config_json(
        R"({"servers":[{"name":"a","transport":"stdio","command":"mcp-server","args":["--flag","two words"],
            "env":{"TOKEN":"env-secret"}}]})"));
    REQUIRE(stdio);
    REQUIRE(stdio->mcp.servers.at(0).transport == "stdio");
    REQUIRE(stdio->mcp.servers.at(0).command == "mcp-server");
    REQUIRE(stdio->mcp.servers.at(0).args.size() == 2);
    REQUIRE(stdio->mcp.servers.at(0).args.at(1) == "two words");
    REQUIRE(stdio->mcp.servers.at(0).env.at("TOKEN") == "env-secret");
    REQUIRE(stdio->mcp.servers.at(0).endpoint.empty());
    auto mistyped = parse_config(config_json(R"({"servers":[{"name":"a","transport":"stdo","command":"x"}]})"));
    REQUIRE(!mistyped);
    REQUIRE(mistyped.error().message == R"(mcp.servers[0].transport must be "http" or "stdio")");

    /* A stdio server needs its command, an args list with no control byte and an env map of name/value pairs; the
       http keys name no transport there. Each refusal names the index and never echoes a value. */
    auto no_command = parse_config(config_json(R"({"servers":[{"name":"a","transport":"stdio"}]})"));
    REQUIRE(!no_command);
    REQUIRE(no_command.error().message == "mcp.servers[0].command must be non-empty and carry no control byte");
    for (const char* env : {R"({"Bad Name":"v"})", R"({"X=v":"v"})", R"({"X":"v\nforged"})", R"({"":"v"})"}) {
        INFO(env);
        auto bad = parse_config(config_json(R"({"servers":[{"name":"a","transport":"stdio","command":"x","env":)" +
                                            std::string{env} + "}]}"));
        REQUIRE(!bad);
        REQUIRE(bad.error().message == "mcp.servers[0].env carries an invalid variable name or value");
        REQUIRE(!bad.error().message.contains("forged"));
    }
    auto http_key_on_stdio = parse_config(config_json(
        R"({"servers":[{"name":"a","transport":"stdio","command":"x","endpoint":"https://example.com/mcp"}]})"));
    REQUIRE(!http_key_on_stdio);
    REQUIRE(http_key_on_stdio.error().message == "mcp.servers[0].endpoint is only for an http server");
    auto headers_on_stdio = parse_config(config_json(
        R"({"servers":[{"name":"a","transport":"stdio","command":"x","headers":{"Authorization":"secret"}}]})"));
    REQUIRE(!headers_on_stdio);
    REQUIRE(headers_on_stdio.error().message == "mcp.servers[0].headers is only for an http server");
    REQUIRE(!headers_on_stdio.error().message.contains("secret"));
    auto control_arg = parse_config(
        config_json(R"({"servers":[{"name":"a","transport":"stdio","command":"x","args":["ok","bad\narg"]}]})"));
    REQUIRE(!control_arg);
    REQUIRE(control_arg.error().message == "mcp.servers[0].args carries a control byte");
    auto command_on_http =
        parse_config(config_json(R"({"servers":[{"name":"a","endpoint":"https://example.com/mcp","command":"x"}]})"));
    REQUIRE(!command_on_http);
    REQUIRE(command_on_http.error().message == "mcp.servers[0].command is only for a stdio server");

    /* Every endpoint is held to the scheme and authority rule while the document is still JSON, and the reason
       never echoes the text, which may carry a credential. */
    for (const char* endpoint :
         {"", "ftp://example.com/mcp", "example.com/mcp", "http://", "https://", "http://u:secret@example.com/mcp",
          "https://example.com/m cp", "https://example.com/mcp\n"}) {
        INFO(endpoint);
        const auto document =
            config_json(R"({"servers":[{"name":"a","endpoint":)" + fmt::format("{:?}", endpoint) + "}]}");
        auto bad = parse_config(document);
        REQUIRE(!bad);
        REQUIRE(bad.error().code == ErrorCode::config_invalid);
        REQUIRE(bad.error().message == fmt::format("mcp.servers[0].endpoint {}", kEndpointRule));
        REQUIRE(!bad.error().message.contains("secret"));
    }

    /* A header name with a space, a colon or a control byte, or a value with a control byte, is refused and never
       echoed; the empty header map is the default and is allowed. */
    for (const char* headers :
         {R"({"Bad Header":"v"})", R"({"X-Test:evil":"v"})", R"({"X-Test":"v\nforged"})", R"({"":"v"})"}) {
        INFO(headers);
        auto bad =
            parse_config(config_json(R"({"servers":[{"name":"a","endpoint":"https://example.com/mcp","headers":)" +
                                     std::string{headers} + "}]}"));
        REQUIRE(!bad);
        REQUIRE(bad.error().message == fmt::format("mcp.servers[0].headers {}", kHeaderRule));
        REQUIRE(!bad.error().message.contains("secret"));
    }

    /* The two timeouts are whole numbers inside their bounds, each named by index. */
    for (const char* bad_value : {"0", "61", "1.5", "4294967296"}) {
        INFO(bad_value);
        auto bad = parse_config(config_json(fmt::format(
            R"({{"servers":[{{"name":"a","endpoint":"https://example.com/mcp","connect_timeout_sec":{}}}]}})",
            bad_value)));
        REQUIRE(!bad);
        REQUIRE(bad.error().message.starts_with("mcp.servers[0].connect_timeout_sec"));
    }
    for (const char* bad_value : {"0", "601", "2.5", "-1"}) {
        INFO(bad_value);
        auto bad = parse_config(config_json(
            fmt::format(R"({{"servers":[{{"name":"a","endpoint":"https://example.com/mcp","call_timeout_sec":{}}}]}})",
                        bad_value)));
        REQUIRE(!bad);
        REQUIRE(bad.error().message.starts_with("mcp.servers[0].call_timeout_sec"));
    }

    /* A key this build does not read is refused by its dot path, at the section and inside one server. */
    auto unknown = parse_config(config_json(R"({"server":[]})"));
    REQUIRE(!unknown);
    REQUIRE(unknown.error().message == "unknown key 'mcp.server'");
    auto unknown_server =
        parse_config(config_json(R"({"servers":[{"name":"a","endpoint":"https://example.com/mcp","header":{}}]})"));
    REQUIRE(!unknown_server);
    REQUIRE(unknown_server.error().message == "unknown key 'mcp.servers[0].header'");

    /* A wrong type is config_invalid. */
    for (const char* server : {R"("a")", R"({"name":5})", R"({"headers":"x"})", R"({"connect_timeout_sec":"x"})"}) {
        INFO(server);
        auto bad = parse_config(config_json(std::string{R"({"servers":[)"} + server + "]}"));
        REQUIRE(!bad);
        REQUIRE(bad.error().code == ErrorCode::config_invalid);
    }
}

/* The same rules for a Config built in code, which a test or a future host may do: validate_config() names the
   server by its index and never echoes its values. */
TEST_CASE("config: validate_config holds an in-code mcp server list to the same rules", "[core][config]") {
    auto parsed =
        parse_config(R"({"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})");
    REQUIRE(parsed);
    Config cfg = std::move(*parsed);
    REQUIRE(validate_config(cfg).empty());

    McpServerSettings server;
    server.name = "a";
    server.endpoint = "https://example.com/mcp";
    server.headers.emplace("Authorization", "Bearer secret-token");
    cfg.mcp.servers = {server};
    REQUIRE(validate_config(cfg).empty());

    cfg.mcp.servers.at(0).endpoint = "ftp://example.com/mcp";
    REQUIRE(validate_config(cfg) == fmt::format("mcp.servers[0].endpoint {}", kEndpointRule));
    cfg.mcp.servers.at(0).endpoint = "http://u:secret@example.com/mcp";
    REQUIRE(validate_config(cfg) == fmt::format("mcp.servers[0].endpoint {}", kEndpointRule));
    REQUIRE(!validate_config(cfg).contains("secret"));
    cfg.mcp.servers.at(0).endpoint = "https://example.com/mcp";

    cfg.mcp.servers.at(0).headers.clear();
    cfg.mcp.servers.at(0).headers.emplace("X-Test", "v\nforged");
    REQUIRE(validate_config(cfg) == fmt::format("mcp.servers[0].headers {}", kHeaderRule));
    cfg.mcp.servers.at(0).headers.clear();

    cfg.mcp.servers.at(0).connect_timeout_sec = 0;
    REQUIRE(validate_config(cfg) == "mcp.servers[0].connect_timeout_sec must be between 1 and 60");
    cfg.mcp.servers.at(0).connect_timeout_sec = 2;
    cfg.mcp.servers.at(0).call_timeout_sec = 601;
    REQUIRE(validate_config(cfg) == "mcp.servers[0].call_timeout_sec must be between 1 and 600");
    cfg.mcp.servers.at(0).call_timeout_sec = 10;
    cfg.mcp.servers.at(0).transport = "stdio";
    REQUIRE(validate_config(cfg) == "mcp.servers[0].command must be non-empty and carry no control byte");
    cfg.mcp.servers.at(0).command = "mcp-server";
    REQUIRE(validate_config(cfg) == "mcp.servers[0].endpoint is only for an http server");
    cfg.mcp.servers.at(0).endpoint.clear();
    cfg.mcp.servers.at(0).env.emplace("TOKEN", "v");
    REQUIRE(validate_config(cfg).empty());
    cfg.mcp.servers.at(0).env.clear();
    cfg.mcp.servers.at(0).transport = "other";
    REQUIRE(validate_config(cfg) == R"(mcp.servers[0].transport must be "http" or "stdio")");
}

} // namespace aw::smlq_sfw::core
