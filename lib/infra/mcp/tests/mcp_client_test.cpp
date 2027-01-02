/** @file mcp_client_test.cpp The MCP client's happy paths over a scripted transport: the initialize handshake once per
    server, the request ids and headers it sends, a JSON tools/list, an SSE tools/call whose content is joined with a
    fixed note for a non-text item, the server revision a changed list bumps, and the default bounds */

#include "mcp_fake.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::mcp {

namespace {

using core::McpCallStatus;
using core::McpServerState;
using core::McpTransport;
using testing::accepted;
using testing::json_answer;
using testing::LogCapture;
using testing::Rig;

constexpr std::string_view kSecret = "secret-token-9f3a";
constexpr std::string_view kEndpoint = "https://mcp.example.com/mcp";

/* The initialize result every case answers with: any object is accepted, so one shape is enough. */
nlohmann::json initialize_result() {
    return {{"protocolVersion", "2025-06-18"},
            {"capabilities", nlohmann::json::object()},
            {"serverInfo", {{"name", "test"}, {"version", "1"}}}};
}

/* The client's own defaults, pinned: the 1 MiB body ceiling, the 5 s list bound and enabled until told otherwise. */
TEST_CASE("mcp: the client's default bounds are the documented ones", "[mcp]") {
    CHECK(kMaxMcpBodyBytes == (std::size_t{1} << 20U));
    const McpClientOptions defaults;
    CHECK(defaults.enabled);
    CHECK(defaults.list_timeout == std::chrono::milliseconds{5000});
    CHECK(defaults.max_body_bytes == kMaxMcpBodyBytes);
}

/* The sequence: initialize id 1, notifications/initialized without an id, tools/list id 2 — the server's configured
   header on every POST beside the client's Accept, the media type JSON, the two bounds the options name, one state
   report and the first revision. */
TEST_CASE("mcp: one list is initialize, initialized and tools/list in order", "[mcp]") {
    Rig rig;
    const auto tools =
        nlohmann::json::array({{{"name", "alpha"},
                                {"description", "A tool"},
                                {"inputSchema", {{"type", "object"}, {"properties", {{"x", {{"type", "string"}}}}}}}},
                               {{"name", "beta"}, {"inputSchema", nlohmann::json::object()}}});
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(json_answer(2, {{"tools", tools}}));
    LogCapture logs;

    const auto listed = rig.list();
    REQUIRE(listed);
    REQUIRE(listed->size() == 2);
    CHECK(listed->at(0).name == "alpha");
    CHECK(listed->at(0).description == "A tool");
    const auto schema = nlohmann::json::parse(listed->at(0).input_schema_json);
    CHECK(schema.at("type") == "object");
    CHECK(listed->at(1).name == "beta");
    CHECK(listed->at(1).description.empty());
    CHECK(listed->at(1).input_schema_json == "{}");

    const auto calls = rig.transport->calls();
    REQUIRE(calls.size() == 3);
    for (const auto& call : calls) {
        CHECK(call.url == kEndpoint);
        CHECK(call.content_type == "application/json");
        CHECK(call.connect_timeout == std::chrono::milliseconds{2000});
        CHECK(call.total_timeout == std::chrono::milliseconds{5000});
        CHECK(call.max_body_bytes == 4096);
        REQUIRE(call.headers.size() == 2);
        CHECK(call.headers.at(0) == "Authorization: Bearer secret-token-9f3a");
        /* The client's Accept is last, whatever the configuration names. */
        CHECK(call.headers.at(1) == "Accept: application/json, text/event-stream");
    }

    const auto init = nlohmann::json::parse(calls.at(0).body);
    CHECK(init.at("jsonrpc") == "2.0");
    CHECK(init.at("id") == 1);
    CHECK(init.at("method") == "initialize");
    CHECK(init.at("params").at("protocolVersion") == "2025-06-18");
    CHECK(init.at("params").at("capabilities") == nlohmann::json::object());
    CHECK(init.at("params").at("clientInfo").at("name") == "smlq_sfw");
    CHECK(!init.at("params").at("clientInfo").at("version").get<std::string>().empty());

    const auto notified = nlohmann::json::parse(calls.at(1).body);
    CHECK(notified.at("jsonrpc") == "2.0");
    CHECK(notified.at("method") == "notifications/initialized");
    CHECK(!notified.contains("id"));

    const auto list = nlohmann::json::parse(calls.at(2).body);
    CHECK(list.at("id") == 2);
    CHECK(list.at("method") == "tools/list");
    CHECK(list.at("params") == nlohmann::json::object());

    /* A list is no tool call, so the call counter and its histogram moved by nothing. */
    CHECK(rig.telemetry->call_statuses.empty());
    CHECK(rig.telemetry->call_seconds.empty());
    CHECK(rig.telemetry->count(McpTransport::http, McpServerState::connected) == 1);
    CHECK(rig.telemetry->count(McpTransport::http, McpServerState::failed) == 0);
    const auto statuses = rig.client->servers();
    REQUIRE(statuses.size() == 1);
    CHECK(statuses.at(0).name == "alpha");
    CHECK(statuses.at(0).transport == McpTransport::http);
    CHECK(statuses.at(0).state == McpServerState::connected);
    CHECK(statuses.at(0).revision == 1);

    /* No record carries the configured header. */
    for (const auto& line : logs.lines())
        CHECK(!line.contains(kSecret));
}

/* A tools/call answered as an event stream: a notification event is skipped, the response's JSON is split across two
   `data:` lines, the text items are joined and a non-text item becomes the fixed note. The call is bounded by the
   server's `call_timeout`, not the list bound, and its latency is the injected clock's. */
TEST_CASE("mcp: an SSE call joins text content and replaces a non-text item with one note", "[mcp]") {
    Rig rig;
    const std::string stream = "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\"}\n\n"
                               "event: message\n"
                               "data: {\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"content\":[\n"
                               "data: {\"type\":\"text\",\"text\":\"hel\"},{\"type\":\"text\",\"text\":\"lo\"},"
                               "{\"type\":\"image\",\"data\":\"AAAA\"}]}}\n\n";
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(http::HttpResponse{200, stream, {}, "text/event-stream"});
    LogCapture logs;

    const auto answer = rig.call("alpha", "run", R"({"key":"value"})");
    REQUIRE(answer);
    CHECK(answer->content == "hel\nlo\n[non-text content]");
    CHECK_FALSE(answer->is_error);

    const auto calls = rig.transport->calls();
    REQUIRE(calls.size() == 3);
    CHECK(calls.at(2).total_timeout == std::chrono::milliseconds{10000});
    const auto body = nlohmann::json::parse(calls.at(2).body);
    CHECK(body.at("id") == 2);
    CHECK(body.at("method") == "tools/call");
    CHECK(body.at("params").at("name") == "run");
    CHECK(body.at("params").at("arguments").at("key") == "value");

    REQUIRE(rig.telemetry->call_statuses == std::vector{McpCallStatus::ok});
    REQUIRE(rig.telemetry->call_seconds == std::vector<double>{0.25});
    CHECK(!logs.line_containing(spdlog::level::debug, "mcp: call server=alpha tool=run status=ok").empty());
    /* The header value, the argument and the result are in no record. */
    for (const auto& line : logs.lines()) {
        CHECK(!line.contains(kSecret));
        CHECK(!line.contains("value"));
        CHECK(!line.contains("hel"));
    }
}

/* The media type is what stands before the parameter: a server that names the stream's charset in its Content-Type is
   answered as an event stream all the same, and the content is joined as above. */
TEST_CASE("mcp: an event-stream answer with a charset parameter is read as a stream", "[mcp]") {
    Rig rig;
    const std::string stream = "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\"}\n\n"
                               "event: message\n"
                               "data: {\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"content\":[\n"
                               "data: {\"type\":\"text\",\"text\":\"hel\"},{\"type\":\"text\",\"text\":\"lo\"},"
                               "{\"type\":\"image\",\"data\":\"AAAA\"}]}}\n\n";
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(http::HttpResponse{200, stream, {}, "text/event-stream; charset=utf-8"});

    const auto answer = rig.call();
    REQUIRE(answer);
    CHECK(answer->content == "hel\nlo\n[non-text content]");
    CHECK_FALSE(answer->is_error);
}

/* The server's own isError flag is an answer, not a failure: the call answered, so the metric says ok and the result
   carries the flag. */
TEST_CASE("mcp: a tools/call result marked isError is still an answered call", "[mcp]") {
    Rig rig;
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(json_answer(
        2, {{"content", nlohmann::json::array({{{"type", "text"}, {"text", "nope"}}})}, {"isError", true}}));
    LogCapture logs;
    const auto answer = rig.call();
    REQUIRE(answer);
    CHECK(answer->content == "nope");
    CHECK(answer->is_error);
    REQUIRE(rig.telemetry->call_statuses == std::vector{McpCallStatus::ok});
}

/* The revision is the catalog holder's refresh signal: it starts at 0, the first list makes it 1 whatever the list
   holds, an unchanged list keeps it and a changed one bumps it; the handshake happens once, not per list. */
TEST_CASE("mcp: a changed tools/list bumps the server's revision and the handshake is once", "[mcp]") {
    Rig rig;
    const auto alpha = nlohmann::json::array({{{"name", "alpha"}, {"inputSchema", nlohmann::json::object()}}});
    const auto beta = nlohmann::json::array({{{"name", "beta"}, {"inputSchema", nlohmann::json::object()}}});
    rig.transport->answer(json_answer(1, initialize_result()));
    rig.transport->answer(accepted());
    rig.transport->answer(json_answer(2, {{"tools", alpha}}));
    rig.transport->answer(json_answer(3, {{"tools", alpha}}));
    rig.transport->answer(json_answer(4, {{"tools", beta}}));
    LogCapture logs;

    REQUIRE(rig.list());
    CHECK(rig.client->servers().at(0).revision == 1);
    REQUIRE(rig.list());
    CHECK(rig.client->servers().at(0).revision == 1);
    REQUIRE(rig.list());
    CHECK(rig.client->servers().at(0).revision == 2);
    /* One initialize, one notification, one list per call: the ids were 1, 2, 3 and 4. */
    REQUIRE(rig.transport->calls().size() == 5);
    CHECK(nlohmann::json::parse(rig.transport->calls().at(4).body).at("id") == 4);
}

} // namespace

} // namespace aw::smlq_sfw::infra::mcp
