/** @file codec.hpp The MCP JSON-RPC 2.0 codec: a request or notification message, the result of the response whose id
    it matches (a JSON body or the events of an SSE body), and the two result shapes tools/list and tools/call answer */

#ifndef INFRA_MCP_JSON_RPC_CODEC_HPP
#define INFRA_MCP_JSON_RPC_CODEC_HPP

/* The protocol's messages and nothing of the transport that carries them: JSON-RPC 2.0 ids and responses, the
   result of `tools/list` and `tools/call`, and the media type that tells a JSON body from an event stream. A
   malformed answer is `mcp_protocol_error` with a fixed message — the server's words are never echoed. */

#include "core/error.hpp"
#include "core/mcp/mcp.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::mcp {

/* The one fixed note a content item that is not `type: "text"` becomes: the model reads that something it cannot
   see was there, never the item's own fields. */
inline constexpr std::string_view kNonTextNote = "[non-text content]";

/* `{"jsonrpc":"2.0","id":id,"method":method,"params":params}` */
[[nodiscard]] std::string request_message(std::int64_t id, std::string_view method, const nlohmann::json& params);
/* `{"jsonrpc":"2.0","method":method}` — an initialized notification has no id and no answer to wait for. */
[[nodiscard]] std::string notification_message(std::string_view method);

/* The `result` of the JSON-RPC response whose id is `id` out of a JSON body. */
[[nodiscard]] std::expected<nlohmann::json, core::Error> parse_json_result(std::string_view body, std::int64_t id);
/* The same out of a text/event-stream body: the events are read in order and the first response with `id` wins. */
[[nodiscard]] std::expected<nlohmann::json, core::Error> parse_sse_result(std::string_view body, std::int64_t id);

/* The media type of a Content-Type header: the part before `;`, trimmed and lower-cased. Empty when the header is
   absent. */
[[nodiscard]] std::string media_type(std::string_view content_type);

/* The tools a `tools/list` result carries, in the server's order. A name, a description or an input schema that is
   not the shape the protocol names is a protocol error; an absent description is empty and an absent input schema is
   the empty object. */
[[nodiscard]] std::expected<std::vector<core::McpToolSpec>, core::Error> parse_tool_list(const nlohmann::json& result);
/* The answer a `tools/call` result carries: the text content joined, a fixed note for any other content type, and
   the server's `isError` flag. */
[[nodiscard]] std::expected<core::McpToolResult, core::Error> parse_tool_result(const nlohmann::json& result);

} // namespace aw::smlq_sfw::infra::mcp

#endif // INFRA_MCP_JSON_RPC_CODEC_HPP
