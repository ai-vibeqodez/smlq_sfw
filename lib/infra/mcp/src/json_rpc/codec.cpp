/** @file codec.cpp The JSON-RPC message builders and the response readers: a malformed answer is one fixed
    `mcp_protocol_error`, never the server's words */

#include "codec.hpp"

#include "http/sse_reader.hpp"

#include "core/json/read.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::mcp {

namespace {

[[nodiscard]] std::unexpected<core::Error> protocol(std::string message) {
    return std::unexpected(core::Error{core::ErrorCode::mcp_protocol_error, std::move(message)});
}

/* One parsed JSON-RPC message: the 2.0 version, the request's id and its `result`, else the fixed reason. An
   `error` object's numeric code is the one thing of it that is said — never its message. */
[[nodiscard]] std::expected<nlohmann::json, core::Error> response_result(const nlohmann::json& doc, std::int64_t id) {
    if (!doc.is_object()) return protocol("the answer is not a JSON object");
    const auto version = doc.find("jsonrpc");
    if (version == doc.end() || !version->is_string() || version->get<std::string>() != "2.0") {
        return protocol("the answer is not a JSON-RPC 2.0 response");
    }
    const auto response_id = doc.find("id");
    if (response_id == doc.end()) return protocol("the answer carries no id");
    if (response_id->is_number_unsigned()) {
        if (response_id->get<std::uint64_t>() != static_cast<std::uint64_t>(id)) {
            return protocol("the answer's id is not the request's");
        }
    } else if (response_id->is_number_integer()) {
        if (response_id->get<std::int64_t>() != id) return protocol("the answer's id is not the request's");
    } else {
        return protocol("the answer's id is not a number");
    }
    if (const auto error = doc.find("error"); error != doc.end()) {
        if (error->is_object()) {
            /* The code is said only as a whole number that fits: one past int64 would be said as a negative the
               server never wrote. */
            const auto code = error->find("code");
            if (code != error->end()) {
                if (const auto value = core::read_int64(*code)) {
                    return protocol(fmt::format("the server answered JSON-RPC error {}", *value));
                }
            }
        }
        return protocol("the server answered a JSON-RPC error");
    }
    const auto result = doc.find("result");
    if (result == doc.end()) return protocol("the answer carries no result");
    return *result;
}

} // namespace

std::string request_message(std::int64_t id, std::string_view method, const nlohmann::json& params) {
    return nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"method", std::string{method}}, {"params", params}}.dump();
}

std::string notification_message(std::string_view method) {
    return nlohmann::json{{"jsonrpc", "2.0"}, {"method", std::string{method}}}.dump();
}

std::string media_type(std::string_view content_type) {
    const auto semicolon = content_type.find(';');
    auto type = content_type.substr(0, semicolon);
    const auto start = type.find_first_not_of(" \t");
    const auto end = type.find_last_not_of(" \t");
    if (start == std::string_view::npos || end == std::string_view::npos) return {};
    type = type.substr(start, end - start + 1);
    std::string lowered{type};
    std::ranges::transform(lowered, lowered.begin(),
                           [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
    return lowered;
}

std::expected<nlohmann::json, core::Error> parse_json_result(std::string_view body, std::int64_t id) {
    const auto doc = nlohmann::json::parse(body, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) return protocol("the answer is not JSON");
    return response_result(doc, id);
}

std::expected<nlohmann::json, core::Error> parse_sse_result(std::string_view body, std::int64_t id) {
    http::SseReader reader;
    if (!reader.feed(body, body.size())) return protocol("the event stream is not readable");
    while (auto event = reader.next()) {
        const auto doc = nlohmann::json::parse(*event, nullptr, /*allow_exceptions=*/false);
        if (doc.is_discarded()) return protocol("an event's data is not JSON");
        /* A notification (no id) is no answer to the request this reader waits for. */
        if (doc.is_object() && doc.contains("id")) return response_result(doc, id);
        if (!doc.is_object()) return protocol("an event's data is not a JSON object");
    }
    return protocol("the event stream carries no response");
}

std::expected<std::vector<core::McpToolSpec>, core::Error> parse_tool_list(const nlohmann::json& result) {
    if (!result.is_object()) return protocol("the tools/list result is not an object");
    const auto tools = result.find("tools");
    if (tools == result.end() || !tools->is_array()) {
        return protocol("the tools/list result carries no tools array");
    }
    std::vector<core::McpToolSpec> specs;
    specs.reserve(tools->size());
    for (const auto& tool : *tools) {
        if (!tool.is_object()) return protocol("a tools/list entry is not an object");
        const auto name = tool.find("name");
        if (name == tool.end() || !name->is_string() || name->get<std::string>().empty()) {
            return protocol("a tools/list entry has no name");
        }
        core::McpToolSpec spec;
        spec.name = name->get<std::string>();
        if (const auto description = tool.find("description"); description != tool.end()) {
            if (!description->is_string()) return protocol("a tools/list entry's description is not a string");
            spec.description = description->get<std::string>();
        }
        if (const auto schema = tool.find("inputSchema"); schema != tool.end()) {
            if (!schema->is_object()) return protocol("a tools/list entry's inputSchema is not an object");
            spec.input_schema_json = schema->dump();
        } else {
            spec.input_schema_json = "{}";
        }
        specs.push_back(std::move(spec));
    }
    return specs;
}

std::expected<core::McpToolResult, core::Error> parse_tool_result(const nlohmann::json& result) {
    if (!result.is_object()) return protocol("the tools/call result is not an object");
    core::McpToolResult answer;
    if (const auto is_error = result.find("isError"); is_error != result.end()) {
        if (!is_error->is_boolean()) return protocol("the tools/call result's isError is not a boolean");
        answer.is_error = is_error->get<bool>();
    }
    const auto content = result.find("content");
    if (content == result.end()) return answer;
    if (!content->is_array()) return protocol("the tools/call result's content is not an array");
    bool first = true;
    for (const auto& item : *content) {
        if (!item.is_object()) return protocol("a tools/call content entry is not an object");
        const auto type = item.find("type");
        if (type == item.end() || !type->is_string()) return protocol("a tools/call content entry has no type");
        std::string piece;
        if (type->get<std::string>() == "text") {
            const auto text = item.find("text");
            if (text == item.end() || !text->is_string()) return protocol("a tools/call text entry has no text");
            piece = text->get<std::string>();
        } else {
            piece = std::string{kNonTextNote};
        }
        if (!first) answer.content.push_back('\n');
        answer.content += piece;
        first = false;
    }
    return answer;
}

} // namespace aw::smlq_sfw::infra::mcp
