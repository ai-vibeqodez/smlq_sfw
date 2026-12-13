/** @file history_export_parser.cpp The export's field mapping: chats.list, each message's ids, its UTC instant, its
    text (a string or the entity array) and the direction its sender implies; anything unreadable becomes one entry
    with a fixed reason */

#include "history_export_parser.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::storage {

namespace {

using json = nlohmann::json;

/* The one refusal of a document that is not an export, logged like every other failure. */
core::Error invalid(std::string message, const core::TraceId& trace_id) {
    const core::Error error{core::ErrorCode::memory_import_invalid, std::move(message), trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(error.code),
               error.code_name());
    return error;
}

/* An integer field, written as a number or as the decimal string Telegram sometimes uses (`date_unixtime`). Absent,
   of the wrong JSON type, or outside int64 is none. */
std::optional<std::int64_t> read_i64(const json& object, std::string_view field) {
    const auto it = object.find(std::string{field});
    if (it == object.end()) return std::nullopt;
    if (it->is_number_unsigned()) {
        const auto value = it->get<std::uint64_t>();
        if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return std::nullopt;
        return static_cast<std::int64_t>(value);
    }
    if (it->is_number_integer()) return it->get<std::int64_t>();
    if (!it->is_string()) return std::nullopt;
    const auto& text = it->get_ref<const std::string&>();
    std::int64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

/* The message's text: one string, or the entity array in which plain runs are strings and every other run is an
   object carrying its piece. A media message with no caption has none, and is skipped rather than stored empty. */
std::string text_of(const json& message) {
    const auto it = message.find("text");
    if (it == message.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (!it->is_array()) return {};
    std::string text;
    for (const auto& part : *it) {
        if (part.is_string()) {
            text += part.get_ref<const std::string&>();
        } else if (part.is_object()) {
            if (const auto piece = part.find("text"); piece != part.end() && piece->is_string())
                text += piece->get_ref<const std::string&>();
        }
    }
    return text;
}

/* `from_id` is `<type><id>` (`user123456`, `chat123`, `channel123`): the id is the digit run after the type. A
   sender the export does not name is 0, which no user id is. */
std::int64_t sender_of(const json& message) {
    const auto it = message.find("from_id");
    if (it == message.end() || !it->is_string()) return 0;
    const auto& text = it->get_ref<const std::string&>();
    const auto first_digit = text.find_first_of("0123456789");
    if (first_digit == std::string::npos) return 0;
    std::int64_t value = 0;
    const auto parsed = std::from_chars(text.data() + first_digit, text.data() + text.size(), value);
    return parsed.ec == std::errc{} ? value : 0;
}

ExportEntry quarantined(std::string key, std::string reason) {
    ExportEntry entry;
    entry.key = std::move(key);
    entry.kind = ExportEntryKind::quarantined;
    entry.reason = std::move(reason);
    return entry;
}

ExportEntry skipped(std::string key, std::string reason) {
    ExportEntry entry;
    entry.key = std::move(key);
    entry.kind = ExportEntryKind::skipped;
    entry.reason = std::move(reason);
    return entry;
}

/* A Timestamp is milliseconds: a seconds value outside these bounds would overflow the seconds-to-milliseconds
   conversion, so the export's instant is range-checked before it becomes one. The bounds are the truncating seconds
   of the millisecond type's own limits, so the conversion back never leaves the type. */
constexpr std::int64_t kMaxTimestampSeconds =
    std::chrono::duration_cast<std::chrono::seconds>(core::Timestamp::max().time_since_epoch()).count();
constexpr std::int64_t kMinTimestampSeconds =
    std::chrono::duration_cast<std::chrono::seconds>(core::Timestamp::min().time_since_epoch()).count();

/* One record of one chat: the (chat, message) pair when it has one, the UTC instant from `date_unixtime`, the
   direction the owner id implies, the text, and whether the post was forwarded. Every refusal is a fixed sentence,
   never a field of the record. */
ExportEntry parse_message(const json& message, std::int64_t chat_id, std::optional<std::int64_t> owner,
                          std::size_t ordinal) {
    const auto fallback = fmt::format("record:{}", ordinal);
    if (!message.is_object()) return quarantined(fallback, "the record is not an object");
    const auto id = read_i64(message, "id");
    if (!id) return quarantined(fallback, "the message has no id");
    /* The key is the record's own (chat, message) pair whatever its kind, so a service message is still one entry the
       cursor can name and pass over. */
    const std::string key = fmt::format("{}:{}", chat_id, *id);
    if (const auto type = message.find("type");
        type != message.end() && type->is_string() && type->get_ref<const std::string&>() != "message") {
        return skipped(key, "the record is not a message");
    }
    const auto date = read_i64(message, "date_unixtime");
    if (!date) return quarantined(key, "the message has no date_unixtime");
    if (*date < kMinTimestampSeconds || *date > kMaxTimestampSeconds) {
        return quarantined(key, "the message date is outside the supported range");
    }
    std::string text = text_of(message);
    if (text.empty()) return skipped(key, "the message carries no text");

    ExportEntry entry;
    entry.key = key;
    entry.message.chat_id = chat_id;
    entry.message.message_id = *id;
    entry.message.sender_user_id = sender_of(message);
    entry.message.direction = owner.has_value() && entry.message.sender_user_id == *owner
                                  ? core::MessageDirection::outgoing
                                  : core::MessageDirection::incoming;
    entry.message.text = std::move(text);
    entry.message.created_at = core::Timestamp{std::chrono::seconds{*date}};
    entry.message.source = "imported";
    /* A forward's display name is the export's own and is never kept: the mark alone is stored, so the prompt frames an
       imported forward's words exactly as it frames a live one's. */
    if (const auto forwarded = message.find("forwarded_from");
        forwarded != message.end() && forwarded->is_string() && !forwarded->get_ref<const std::string&>().empty()) {
        entry.message.kind = core::MessageKind::forwarded;
    }
    return entry;
}

/* The chats to read: `chats.list` of a full export, or the root object of a single-chat one. An export with neither
   is not an export. */
std::vector<const json*> chat_objects(const json& document) {
    std::vector<const json*> chats;
    if (const auto section = document.find("chats"); section != document.end() && section->is_object()) {
        if (const auto list = section->find("list"); list != section->end() && list->is_array()) {
            for (const auto& chat : *list) {
                if (chat.is_object()) chats.push_back(&chat);
            }
        }
    }
    if (chats.empty() && document.is_object() && document.contains("messages")) chats.push_back(&document);
    return chats;
}

} // namespace

std::expected<ExportContents, core::Error> parse_export(std::string_view text, const core::TraceId& trace_id) {
    const json document = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (document.is_discarded()) return std::unexpected(invalid("the export is not JSON", trace_id));

    std::optional<std::int64_t> owner;
    if (const auto info = document.find("personal_information"); info != document.end() && info->is_object())
        owner = read_i64(*info, "user_id");
    if (!owner) {
        tel::Warn("storage: history import trace={} — the export names no personal_information.user_id, so every "
                  "message is imported as incoming",
                  trace_id);
    }

    const auto chats = chat_objects(document);
    if (chats.empty()) {
        return std::unexpected(invalid("the export has no chats.list, so it is not a Telegram JSON export", trace_id));
    }

    ExportContents contents;
    std::size_t ordinal = 0;
    for (const auto* chat : chats) {
        const auto chat_id = read_i64(*chat, "id");
        const auto messages = chat->find("messages");
        if (!chat_id) {
            contents.entries.push_back(quarantined(fmt::format("record:{}", ordinal++), "the chat has no id"));
            continue;
        }
        if (messages == chat->end() || !messages->is_array()) continue;
        for (const auto& message : *messages) {
            contents.entries.push_back(parse_message(message, *chat_id, owner, ordinal++));
        }
    }
    return contents;
}

} // namespace aw::smlq_sfw::infra::storage
