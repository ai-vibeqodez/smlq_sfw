/** @file mcp_failures_test.cpp The MCP client's failures over a scripted transport: an initialize or list that
    cannot be answered is mcp_unavailable with one Warn, a call's timeout, protocol error and body cap take their own
    codes, an unknown tool is refused before any request, a disabled client asks nothing, a client with no servers
    refuses before any request thread, and no header, argument or server error message reaches a record */

#include "mcp_fake.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::mcp {

namespace {

using core::ErrorCode;
using core::McpCallStatus;
using core::McpServerState;
using core::McpTransport;
using testing::accepted;
using testing::json_answer;
using testing::LogCapture;
using testing::Rig;

constexpr std::string_view kSecret = "secret-token-9f3a";

nlohmann::json initialize_result() {
    return {{"protocolVersion", "2025-06-18"},
            {"capabilities", nlohmann::json::object()},
            {"serverInfo", {{"name", "test"}, {"version", "1"}}}};
}

/* Every scenario's request bodies carry no marker; no record may carry one of these. */
void expect_no_leak(LogCapture& logs) {
    for (const auto& line : logs.lines()) {
        CHECK(!line.contains(kSecret));
        CHECK(!line.contains("arg-marker"));
        CHECK(!line.contains("secret-echo-marker"));
    }
}

} // namespace

/* A server that cannot initialize is mcp_unavailable whatever the cause — a status outside 2xx, a redirect it never
   follows, a body that is not JSON, a missing or wrong media type, a transport deadline — with one Warn naming the
   server and the code, the server left failed, and no further request. A failed list has the same shape. */
TEST_CASE("mcp: an initialize that cannot be answered is mcp_unavailable with one Warn", "[mcp]") {
    const std::vector<testing::Answer> failures = {
        http::HttpResponse{503, {}, {}, {}},
        http::HttpResponse{302, {}, "https://elsewhere.example/mcp", {}},
        http::HttpResponse{200, "not json", {}, "application/json"},
        http::HttpResponse{200, "{}", {}, {}},
        http::HttpResponse{200, "{}", {}, "text/plain"},
        std::unexpected(core::Error{ErrorCode::http_timeout, "curl: operation timed out"}),
    };
    for (const auto& failure : failures) {
        Rig rig;
        LogCapture logs;
        rig.transport->answer(failure);
        const auto listed = rig.list();
        INFO(rig.transport->calls().size());
        REQUIRE(!listed);
        CHECK(listed.error().code == ErrorCode::mcp_unavailable);
        CHECK(!logs.line_containing(spdlog::level::warn, "mcp: server=alpha code=mcp_unavailable").empty());
        CHECK(rig.client->servers().at(0).state == McpServerState::failed);
        CHECK(rig.telemetry->count(McpTransport::http, McpServerState::failed) == 1);
        /* The handshake failed before the notification or a list was ever sent. */
        CHECK(rig.transport->calls().size() == 1);
        expect_no_leak(logs);
    }
}

/* A list whose answer is malformed has the same failure: mcp_unavailable, the server failed and its revision
   unchanged, with no tool exposed. */
TEST_CASE("mcp: a list that cannot be answered leaves the server failed and the revision unchanged", "[mcp]") {
    Rig rig;
    LogCapture logs;
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(json_answer(2, {{"tools", nlohmann::json::array({{{"name", "alpha"}}, {{"name", "run"}}})}}));
    rig.transport->answer(json_answer(3, {{"tools", "not-an-array"}}));
    REQUIRE(rig.list());
    CHECK(rig.client->servers().at(0).revision == 1);
    const auto second = rig.list();
    REQUIRE(!second);
    CHECK(second.error().code == ErrorCode::mcp_unavailable);
    CHECK(rig.client->servers().at(0).state == McpServerState::failed);
    CHECK(rig.client->servers().at(0).revision == 1);
    CHECK(rig.transport->calls().size() == 4);
    CHECK(!logs.line_containing(spdlog::level::warn, "mcp: server=alpha code=mcp_unavailable").empty());
    expect_no_leak(logs);
}

/* A call's failures keep their own codes: a deadline is mcp_timeout, an over-large body and every malformed answer
   are mcp_protocol_error, and a server's own error message is never echoed. Each is one Warn naming the tool, and
   its latency is observed. */
TEST_CASE("mcp: a failed call reports its own code and never the server's words", "[mcp]") {
    struct Scenario {
        testing::Answer answer;
        ErrorCode expected;
        McpCallStatus status;
    };
    const std::vector<Scenario> scenarios = {
        {std::unexpected(core::Error{ErrorCode::http_timeout, "curl: operation timed out"}), ErrorCode::mcp_timeout,
         McpCallStatus::timeout},
        {std::unexpected(core::Error{ErrorCode::http_body_too_large, "the response body crossed its ceiling"}),
         ErrorCode::mcp_protocol_error, McpCallStatus::error},
        {http::HttpResponse{200, "not json", {}, "application/json"}, ErrorCode::mcp_protocol_error,
         McpCallStatus::error},
        {json_answer(99, nlohmann::json::object()), ErrorCode::mcp_protocol_error, McpCallStatus::error},
        {http::HttpResponse{200,
                            R"({"jsonrpc":"2.0","id":2,"error":{"code":-32602,"message":"secret-echo-marker"}})",
                            {},
                            "application/json"},
         ErrorCode::mcp_protocol_error, McpCallStatus::error},
        {json_answer(2, {{"content", "not-an-array"}}), ErrorCode::mcp_protocol_error, McpCallStatus::error},
        {http::HttpResponse{500, {}, {}, {}}, ErrorCode::mcp_unavailable, McpCallStatus::error},
    };
    for (const auto& scenario : scenarios) {
        Rig rig;
        LogCapture logs;
        rig.transport->answer(json_answer(1, initialize_result()));
        rig.transport->answer(accepted());
        rig.transport->answer(scenario.answer);
        const auto result = rig.call("alpha", "run", R"({"key":"arg-marker"})");
        INFO((core::Error{scenario.expected, ""}.code_name()));
        REQUIRE(!result);
        CHECK(result.error().code == scenario.expected);
        REQUIRE(rig.telemetry->call_statuses == std::vector{scenario.status});
        CHECK(rig.telemetry->call_seconds.size() == 1);
        CHECK(!logs.line_containing(spdlog::level::warn, fmt::format("mcp: call server=alpha tool=run code={}",
                                                                     core::Error{scenario.expected, ""}.code_name()))
                   .empty());
        CHECK(rig.transport->calls().size() == 3);
        expect_no_leak(logs);
    }
}

/* The code of an error object is the one thing of it that is said, and only as a whole number that fits: read as a
   signed number, one past int64 would be said as a negative the server never wrote. */
TEST_CASE("mcp: an error code past int64 is not said", "[mcp]") {
    Rig rig;
    LogCapture logs;
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(http::HttpResponse{
        200,
        R"({"jsonrpc":"2.0","id":2,"error":{"code":18446744073709551615,"message":"secret-echo-marker"}})",
        {},
        "application/json"});
    const auto result = rig.call("alpha", "run", R"({"key":"arg-marker"})");
    REQUIRE(!result);
    CHECK(result.error().code == ErrorCode::mcp_protocol_error);
    CHECK(result.error().message == "the server answered a JSON-RPC error");
    REQUIRE(rig.telemetry->call_statuses == std::vector{McpCallStatus::error});
    CHECK(rig.transport->calls().size() == 3);
    expect_no_leak(logs);
}

/* A tool the server's last list did not name is mcp_tool_unknown before any request; an unknown server and a
   disabled client are mcp_unavailable with nothing sent; a tool name carrying a control byte is never logged; and
   arguments that are not a JSON object are refused before the call is sent. */
TEST_CASE("mcp: an unknown tool, server or arguments are refused before a request", "[mcp]") {
    Rig rig;
    LogCapture logs;
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(json_answer(2, {{"tools", nlohmann::json::array({{{"name", "alpha"}}, {{"name", "run"}}})}}));
    REQUIRE(rig.list());

    const auto unknown_tool = rig.call("alpha", "missing", "{}");
    REQUIRE(!unknown_tool);
    CHECK(unknown_tool.error().code == ErrorCode::mcp_tool_unknown);
    CHECK(rig.transport->calls().size() == 3);
    CHECK(!logs.line_containing(spdlog::level::warn, "mcp: call server=alpha tool=missing code=mcp_tool_unknown")
               .empty());

    const auto unknown_server = rig.call("nope", "run", "{}");
    REQUIRE(!unknown_server);
    CHECK(unknown_server.error().code == ErrorCode::mcp_unavailable);
    CHECK(!logs.line_containing(spdlog::level::warn, "mcp: call server=nope tool=run code=mcp_unavailable").empty());

    const auto unknown_list = rig.list("nope");
    REQUIRE(!unknown_list);
    CHECK(unknown_list.error().code == ErrorCode::mcp_unavailable);

    /* A tool name with a newline would forge a record, so the Warn leaves it out entirely. */
    const auto forged = rig.call("alpha", "bad\nname", "{}");
    REQUIRE(!forged);
    CHECK(forged.error().code == ErrorCode::mcp_tool_unknown);
    for (const auto& line : logs.lines())
        CHECK(!line.contains("bad\nname"));
    CHECK(!logs.line_containing(spdlog::level::warn,
                                "mcp: call server=alpha code=mcp_tool_unknown: the tool name is not usable")
               .empty());

    /* The arguments are the model's JSON object: anything else is refused before the tools/call POST, after the
       handshake the server already answered. */
    const auto arguments = rig.call("alpha", "run", "[1,2]");
    REQUIRE(!arguments);
    CHECK(arguments.error().code == ErrorCode::tool_arguments_invalid);
    CHECK(rig.transport->calls().size() == 3);

    REQUIRE(rig.telemetry->call_statuses == std::vector{McpCallStatus::unknown_tool, McpCallStatus::error,
                                                        McpCallStatus::unknown_tool, McpCallStatus::error});
    CHECK(rig.telemetry->call_seconds.empty());
    expect_no_leak(logs);
}

/* A disabled client holds its servers in the disabled state, reports that count, and answers every list with
   mcp_unavailable without a request. */
TEST_CASE("mcp: a disabled client reports its servers disabled and sends nothing", "[mcp]") {
    Rig rig({testing::server_config()}, /*enabled=*/false);
    LogCapture logs;
    REQUIRE(rig.telemetry->count(McpTransport::http, McpServerState::disabled) == 1);
    REQUIRE(rig.telemetry->count(McpTransport::http, McpServerState::failed) == 0);
    const auto statuses = rig.client->servers();
    REQUIRE(statuses.size() == 1);
    CHECK(statuses.at(0).state == McpServerState::disabled);
    CHECK(statuses.at(0).revision == 0);

    const auto listed = rig.list();
    REQUIRE(!listed);
    CHECK(listed.error().code == ErrorCode::mcp_unavailable);
    CHECK(
        !logs.line_containing(spdlog::level::warn, "mcp: server=alpha code=mcp_unavailable: MCP is disabled").empty());
    CHECK(rig.transport->calls().empty());
    CHECK(rig.telemetry->count(McpTransport::http, McpServerState::disabled) == 1);
    expect_no_leak(logs);
}

/* A client built with no server has no request thread at all, and still answers: a list and a call are refused before
   any thread is asked, with the same code, message and records as any unknown name, and nothing is sent. */
TEST_CASE("mcp: a client with no servers answers a list and a call mcp_unavailable before any request thread",
          "[mcp]") {
    Rig rig{std::vector<core::McpServerConfig>{}};
    LogCapture logs;
    REQUIRE(rig.client->servers().empty());

    const auto listed = rig.list("alpha");
    REQUIRE(!listed);
    CHECK(listed.error().code == ErrorCode::mcp_unavailable);
    CHECK(listed.error().message == "no configured MCP server has that name");
    const auto called = rig.call("alpha", "run", "{}");
    REQUIRE(!called);
    CHECK(called.error().code == ErrorCode::mcp_unavailable);
    CHECK(called.error().message == "no configured MCP server has that name");

    CHECK(
        !logs.line_containing(spdlog::level::warn, "mcp: server=alpha code=mcp_unavailable: no such configured server")
             .empty());
    CHECK(!logs.line_containing(spdlog::level::warn, "mcp: call server=alpha tool=run code=mcp_unavailable").empty());
    CHECK(rig.telemetry->call_statuses == std::vector{McpCallStatus::error});
    CHECK(rig.telemetry->call_seconds.empty());
    CHECK(rig.transport->calls().empty());
    expect_no_leak(logs);
}

} // namespace aw::smlq_sfw::infra::mcp
