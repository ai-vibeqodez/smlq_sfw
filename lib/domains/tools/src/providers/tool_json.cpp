/** @file tool_json.cpp The compact result objects and the one argument reader every channel tool shares */

#include "providers/tool_json.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <utility>

namespace aw::smlq_sfw::tools {

namespace {

using nlohmann::json;

/* What Telegram says a chat is, in the one spelling the model reads; `unknown` is a chat TDLib could not describe and
   is reported as such rather than guessed. */
[[nodiscard]] const char* kind_name(core::channel::ChatKind kind) {
    switch (kind) {
    case core::channel::ChatKind::private_chat:
        return "private";
    case core::channel::ChatKind::group:
        return "group";
    case core::channel::ChatKind::channel:
        return "channel";
    case core::channel::ChatKind::unknown:
        return "unknown";
    }
    return "unknown";
}

[[nodiscard]] json chat_json(const core::channel::ChatInfo& chat) {
    return json{
        {"id", chat.chat_id}, {"title", chat.title}, {"kind", kind_name(chat.kind)}, {"unread", chat.unread_count}};
}

/* A message's place and its text: no media, no formatting, no reply tree — what the model needs to name a message and
   read what it said. The date is Unix seconds, the form every log line already uses. */
[[nodiscard]] json message_json(const core::channel::HistoryMessage& message) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(message.sent_at.time_since_epoch());
    return json{{"id", message.message_id},
                {"sender", message.sender_user_id},
                {"date", static_cast<std::int64_t>(seconds.count())},
                {"outgoing", message.is_outgoing},
                {"text", message.text}};
}

} // namespace

std::string code_name(core::ErrorCode code) {
    return std::string{core::Error{code, ""}.code_name()};
}

std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return (static_cast<unsigned char>(byte) & 0xC0U) != 0x80U; }));
}

std::string cut_code_points(std::string_view text, std::size_t max) {
    std::size_t seen = 0;
    std::size_t cut = 0;
    while (cut < text.size() && seen < max) {
        cut += 1;
        while (cut < text.size() && (static_cast<unsigned char>(text.at(cut)) & 0xC0U) == 0x80U)
            ++cut;
        ++seen;
    }
    if (cut >= text.size()) return std::string{text};
    return fmt::format("{}…", text.substr(0, cut));
}

core::ToolResult refusal(std::string message, std::string code) {
    return core::ToolResult{"", json{{"error", std::move(message)}, {"code", std::move(code)}}.dump(), true};
}

std::string chats_json(const std::vector<core::channel::ChatInfo>& chats) {
    auto list = json::array();
    for (const auto& chat : chats)
        list.push_back(chat_json(chat));
    return json{{"chats", std::move(list)}}.dump();
}

std::string messages_json(const std::vector<core::channel::HistoryMessage>& messages) {
    auto list = json::array();
    for (const auto& message : messages)
        list.push_back(message_json(message));
    return json{{"messages", std::move(list)}}.dump();
}

std::optional<core::ToolResult> reject_unknown_keys(const nlohmann::json& arguments,
                                                    std::span<const std::string_view> allowed) {
    for (const auto& [key, value] : arguments.items()) {
        if (std::ranges::find(allowed, key) == allowed.end()) {
            return refusal(fmt::format("the argument '{}' is not one this tool takes", key),
                           code_name(core::ErrorCode::tool_arguments_invalid));
        }
    }
    return std::nullopt;
}

std::expected<std::string, core::ToolResult> read_string(const nlohmann::json& arguments, std::string_view key) {
    const auto entry = arguments.find(key);
    if (entry == arguments.end() || !entry->is_string()) {
        return std::unexpected(refusal(fmt::format("the argument '{}' must be a string", key),
                                       code_name(core::ErrorCode::tool_arguments_invalid)));
    }
    return entry->get<std::string>();
}

} // namespace aw::smlq_sfw::tools
