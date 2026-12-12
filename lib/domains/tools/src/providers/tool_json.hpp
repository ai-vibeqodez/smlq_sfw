/** @file tool_json.hpp The two shapes every channel tool answers with, and the argument reading they share */

#ifndef TOOLS_SRC_PROVIDERS_TOOL_JSON_HPP
#define TOOLS_SRC_PROVIDERS_TOOL_JSON_HPP

/* A tool's answer is what the model reads next, so it is one compact JSON object and never prose: an array of chats
   or of messages for a query, and for a refusal the reason with the code the model corrects from. The reading of the
   arguments is here too, because the rules are the same for every tool — only the schema it accepts differs. */

#include "core/channel/queries.hpp"
#include "core/tools/tool.hpp"

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::tools {

/* A refusal the model reads and corrects from: one object with the reason and the code, and `code` is the name of a
   `core::ErrorCode` — the same vocabulary the executor's own failures use, so the model has one set of words. */
[[nodiscard]] core::ToolResult refusal(std::string message, std::string code);

/* The stable spelling of a code: the executor's `Error` line and a tool's refusal name it the same way, so the model
   has one vocabulary for what went wrong. */
[[nodiscard]] std::string code_name(core::ErrorCode code);

/* The chats of an answer, and the messages of one, as the object the model reads. Both are the seam's own bound and
   never more: the DTOs arrive cut, and nothing here re-derives a limit. */
[[nodiscard]] std::string chats_json(const std::vector<core::channel::ChatInfo>& chats);
[[nodiscard]] std::string messages_json(const std::vector<core::channel::HistoryMessage>& messages);

/* The code points of a text: the unit a schema's stated range and a tool's cut are counted in, so a Russian character
   is one and not its two bytes. */
[[nodiscard]] std::size_t code_points(std::string_view text);

/* The text cut at `max` code points, with an ellipsis when it was longer: the model reads a shorter note rather than a
   broken string. */
[[nodiscard]] std::string cut_code_points(std::string_view text, std::size_t max);

/* The arguments checked against what the tool accepts: a key the schema does not name is refused rather than
   ignored, because a model that wrote it meant something by it. The refusal is the result to return. */
[[nodiscard]] std::optional<core::ToolResult> reject_unknown_keys(const nlohmann::json& arguments,
                                                                  std::span<const std::string_view> allowed);

/* One string argument. A missing key and a value of another type are both the same refusal — the schema said string —
   and no tool reads an argument as text and guesses. */
[[nodiscard]] std::expected<std::string, core::ToolResult> read_string(const nlohmann::json& arguments,
                                                                       std::string_view key);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_TOOL_JSON_HPP
