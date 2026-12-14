/** @file test_mcp_catalog.cpp The MCP catalog merge: normalized names, the reduced schema, the three bounds, the
    version, discovery and the fail-open refresh */

#include "core/mcp/mcp.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "fakes/mcp_client.hpp"
#include "fakes/telemetry.hpp"
#include "log_capture.hpp"
#include "providers/mcp_provider.hpp"
#include "providers/tool_json.hpp"
#include "registry/tool_registry.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

namespace core = aw::smlq_sfw::core;
namespace tools = aw::smlq_sfw::tools;
using tools_test::FakeMcpClient;
using tools_test::RecordingTelemetry;

namespace {

core::McpToolSpec tool(std::string name, std::string description = "does a thing",
                       std::string schema = R"({"type":"object","properties":{}})") {
    return core::McpToolSpec{std::move(name), std::move(description), std::move(schema)};
}

[[nodiscard]] std::size_t rejected(const RecordingTelemetry& telemetry, core::McpToolRejectReason reason) {
    return static_cast<std::size_t>(std::ranges::count(telemetry.mcp_rejected, reason));
}

[[nodiscard]] const core::ToolSpec* find_spec(const core::ToolCatalog& catalog, std::string_view name) {
    for (const auto& spec : catalog.specs) {
        if (spec.name == name) return &spec;
    }
    return nullptr;
}

struct Rig {
    std::shared_ptr<FakeMcpClient> client = std::make_shared<FakeMcpClient>();
    std::shared_ptr<RecordingTelemetry> telemetry = std::make_shared<RecordingTelemetry>();
    std::chrono::steady_clock::time_point now;
    tools::ToolRegistry registry;
    tools::McpToolProvider provider{client, telemetry, [this] { return now; }, registry};

    void advance(std::chrono::seconds by) { now += by; }
};

} // namespace

TEST_CASE("tools: MCP tools are normalized, reduced and unique in the catalog", "[tools][mcp]") {
    tools_test::LogCapture logs;
    Rig rig;
    rig.client->add_server("My-Server",
                           {tool("Get Weather!", "line\nwith  break\n", R"({"type":"object","properties":{}})"),
                            tool("***", "no usable name"), tool("get_weather", "a normalized collision")});
    rig.provider.refresh();

    const auto catalog = rig.registry.catalog();
    REQUIRE(catalog.version == 1);
    REQUIRE(catalog.specs.size() == 1);
    const auto& spec = catalog.specs.front();
    REQUIRE(spec.name == "mcp__my_server__get_weather");
    REQUIRE(spec.description == "line with break");
    REQUIRE(spec.parameters_json == R"({"additionalProperties":false,"properties":{},"type":"object"})");
    REQUIRE(spec.search_text.empty());
    REQUIRE(rig.telemetry->mcp_discovered == 1);
    REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::name) == 2);
    REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::schema) == 0);
    REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::bound) == 0);

    /* One Warn for the name that cannot normalize and one for the collision; no line carries the schema. */
    const auto lines = logs.lines();
    const auto warns = std::ranges::count_if(lines, [](const std::string& line) {
        return line.starts_with("[warning] ") &&
               (line.contains("rejected a tool name") || line.contains("already registered"));
    });
    REQUIRE(warns == 2);
}

TEST_CASE("tools: an MCP schema is reduced to the safe subset, and an unreducible one is dropped", "[tools][mcp]") {
    Rig rig;
    const auto* safe_schema = R"({
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "title": "ignored",
        "type": "object",
        "additionalProperties": true,
        "properties": {
            "city": {"type": "string", "description": "City\nname", "pattern": "^[a-z]+$", "minLength": 1},
            "days": {"type": "integer", "enum": [1, 2, 3], "minimum": 1},
            "on": {"type": "boolean", "description": "the flag"}
        },
        "required": ["city", "days"]
    })";
    nlohmann::json huge_properties = nlohmann::json::object();
    for (int index = 0; index < 12; ++index) {
        huge_properties.emplace("p" + std::to_string(index),
                                nlohmann::json{{"type", "string"}, {"description", std::string(300, 'x')}});
    }
    const nlohmann::json huge{{"type", "object"}, {"properties", huge_properties}};
    rig.client->add_server(
        "s", {tool("Good", "a good tool", safe_schema),
              tool("Array", "an array property", R"({"type":"object","properties":{"x":{"type":"array"}}})"),
              tool("No-Type", "a property without a type",
                   R"({"type":"object","properties":{"x":{"description":"no type"}}})"),
              tool("Unknown-Required", "a required name with no property",
                   R"({"type":"object","properties":{},"required":["ghost"]})"),
              tool("Any-Of", "a structural combination", R"({"type":"object","anyOf":[{"type":"object"}]})"),
              tool("Huge", "a schema over 2 KiB", huge.dump()), tool("Unreadable", "not JSON", "not json"),
              tool("Long-Desc", std::string(300, 'a'))});
    rig.provider.refresh();

    const auto catalog = rig.registry.catalog();
    REQUIRE(catalog.specs.size() == 2);
    const auto* good = find_spec(catalog, "mcp__s__good");
    REQUIRE(good != nullptr);
    REQUIRE(
        good->parameters_json ==
        R"({"additionalProperties":false,"properties":{"city":{"description":"City name","type":"string"},"days":{"enum":[1,2,3],"type":"integer"},"on":{"description":"the flag","type":"boolean"}},"required":["city","days"],"type":"object"})");
    const auto* long_desc = find_spec(catalog, "mcp__s__long_desc");
    REQUIRE(long_desc != nullptr);
    REQUIRE(tools::code_points(long_desc->description) == tools::kMaxMcpDescriptionChars);
    REQUIRE(long_desc->description.ends_with("…"));
    REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::schema) == 6);
    REQUIRE(rig.telemetry->mcp_discovered == 2);
}

TEST_CASE("tools: the per-server, MCP and catalog bounds refuse the tools past them", "[tools][mcp]") {
    SECTION("a server contributes at most sixteen tools") {
        Rig rig;
        std::vector<core::McpToolSpec> twenty;
        twenty.reserve(20);
        for (int index = 0; index < 20; ++index)
            twenty.push_back(tool("t" + std::to_string(index)));
        rig.client->add_server("s", twenty);
        rig.provider.refresh();
        REQUIRE(rig.registry.catalog().specs.size() == 16);
        REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::bound) == 4);
        REQUIRE(rig.telemetry->mcp_discovered == 16);
    }

    SECTION("the catalog holds at most thirty-two MCP tools") {
        Rig rig;
        for (const auto* name : {"s", "t", "u"}) {
            std::vector<core::McpToolSpec> sixteen;
            sixteen.reserve(16);
            for (int index = 0; index < 16; ++index)
                sixteen.push_back(tool(std::string{name} + "_tool_" + std::to_string(index)));
            rig.client->add_server(name, sixteen);
        }
        rig.provider.refresh();
        REQUIRE(rig.registry.catalog().specs.size() == 32);
        REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::bound) == 16);
        REQUIRE(rig.telemetry->mcp_discovered == 32);
    }

    SECTION("the merged catalog holds at most sixty-four tools") {
        Rig rig;
        std::vector<tools::CatalogEntry> locals;
        locals.reserve(40);
        for (int index = 0; index < 40; ++index) {
            locals.push_back(tools::CatalogEntry{
                core::ToolName::unknown,
                core::ToolSpec{"local_" + std::to_string(index), "a local tool", R"({"type":"object"})", {}}});
        }
        rig.registry.add(0, locals);
        std::vector<core::McpToolSpec> sixteen;
        sixteen.reserve(16);
        for (int index = 0; index < 16; ++index)
            sixteen.push_back(tool("m" + std::to_string(index)));
        rig.client->add_server("s", sixteen);
        rig.client->add_server("t", sixteen);
        rig.provider.refresh();
        REQUIRE(rig.registry.catalog().specs.size() == 64);
        REQUIRE(rejected(*rig.telemetry, core::McpToolRejectReason::bound) == 8);
        REQUIRE(rig.telemetry->mcp_discovered == 24);
    }
}

TEST_CASE("tools: an MCP refresh is due once a minute, fail-open, and a down server loses only its tools",
          "[tools][mcp]") {
    Rig rig;
    rig.client->add_server("a", {tool("one")});
    rig.client->add_server("b", {tool("two")});
    rig.provider.refresh();
    REQUIRE(rig.registry.catalog().version == 1);
    REQUIRE(rig.registry.catalog().specs.size() == 2);
    REQUIRE(rig.client->list_count() == 2);

    rig.advance(std::chrono::seconds{30});
    rig.provider.refresh();
    REQUIRE(rig.client->list_count() == 2);
    REQUIRE(rig.registry.catalog().version == 1);

    rig.advance(std::chrono::seconds{30});
    rig.client->set_list_error("a", core::Error{core::ErrorCode::mcp_unavailable, "the server is down"});
    rig.provider.refresh();
    REQUIRE(rig.client->list_count() == 4);
    /* The failed list keeps a's previous tool; the unchanged b does not bump the version. */
    REQUIRE(rig.registry.catalog().specs.size() == 2);
    REQUIRE(rig.registry.catalog().version == 1);
    REQUIRE(find_spec(rig.registry.catalog(), "mcp__a__one") != nullptr);

    /* The failed list left the server in `failed`: the next pass removes only a's tools. */
    rig.provider.refresh();
    REQUIRE(rig.registry.catalog().specs.size() == 1);
    REQUIRE(rig.registry.catalog().version == 2);
    REQUIRE(find_spec(rig.registry.catalog(), "mcp__a__one") == nullptr);
    REQUIRE(find_spec(rig.registry.catalog(), "mcp__b__two") != nullptr);
    REQUIRE(rig.telemetry->mcp_discovered == 1);

    /* A later successful list brings a's tools back, even though the server's revision did not change. */
    rig.advance(std::chrono::seconds{60});
    rig.client->set_list_error("a", std::nullopt);
    rig.provider.refresh();
    REQUIRE(rig.registry.catalog().version == 3);
    REQUIRE(rig.registry.catalog().specs.size() == 2);
    REQUIRE(find_spec(rig.registry.catalog(), "mcp__b__two") != nullptr);
    REQUIRE(rig.telemetry->mcp_discovered == 2);

    /* A disabled server removes its own tools and is not listed. */
    rig.client->set_state("b", core::McpServerState::disabled);
    const auto listed_before = rig.client->list_count();
    rig.provider.refresh();
    REQUIRE(rig.client->list_count() == listed_before);
    REQUIRE(rig.registry.catalog().specs.size() == 1);
    REQUIRE(find_spec(rig.registry.catalog(), "mcp__a__one") != nullptr);
}

TEST_CASE("tools: an MCP tool runs only for a configured and enabled server", "[tools][RULE-ACCESS-10]") {
    Rig rig;
    rig.client->add_server("srv", {tool("Do-Work")});
    rig.provider.refresh();
    REQUIRE(rig.registry.route_of("mcp__srv__do_work").has_value());

    rig.client->set_state("srv", core::McpServerState::disabled);
    core::ToolInvocation invocation;
    invocation.trace_id = "0123456789abcdef";
    invocation.call = core::ToolCall{"call_1", "mcp__srv__do_work", "{}"};
    const auto answered =
        rig.provider
            .call("srv", "Do-Work", invocation, nlohmann::json::object(), aw::tpl::threading::CancellationToken{})
            .result();
    REQUIRE(answered);
    REQUIRE(answered->is_error);
    REQUIRE(nlohmann::json::parse(answered->content).at("code") == "mcp_unavailable");
    REQUIRE(rig.client->recorded_calls().empty());
}
