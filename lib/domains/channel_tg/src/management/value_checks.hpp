/** @file value_checks.hpp The values a management command carries, refused before anything is built: the one Warn and
    `invalid_operation` they share, Telegram's own bounds on a username, a bio, a chat's title and a message's text, the
    message ids one operation may name and the members one creation starts with */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */

/* A value that never leaves the process: each of these refuses a command's own argument — a username, a bio, a text, a
   file's name, a message id — before one TDLib object is built, so a request Telegram would refuse is never sent. The
   value itself is in none of the answers: a check names the field, and the caller logs that field and never the value. */

#ifndef CHANNEL_TG_SRC_MANAGEMENT_VALUE_CHECKS_HPP
#define CHANNEL_TG_SRC_MANAGEMENT_VALUE_CHECKS_HPP

#include "core/channel/management.hpp"
#include "core/error.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <system_error>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

/* A value Telegram would refuse, refused here first: `invalid_operation` before one TDLib object is built, and one Warn
   that names the field — the operator's one question is which of the values was wrong. The value itself is never in that
   line, in the answer or in the row. */
[[nodiscard]] inline std::unexpected<core::Error> value_refused(std::string_view field, std::string reason,
                                                                const core::TraceId& trace_id) {
    telemetry::Warn("channel_tg: management value refused trace_id={} field={} code={} — {}", trace_id, field,
                    core::Error{core::ErrorCode::invalid_operation, ""}.code_name(), reason);
    return std::unexpected(
        core::Error{core::ErrorCode::invalid_operation, fmt::format("{} — {}", field, reason), trace_id});
}

/* A text's length as Telegram counts it — code points, the way every cap of this build counts characters, so a Russian
   bio or message is not refused for being two bytes a character. */
[[nodiscard]] inline std::size_t code_points(const std::string& text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

/* Telegram's own rule for a username, checked before anything is sent: 5 to 32 ASCII letters, digits or underscores,
   and the first character is not a digit. The refusal says what the rule is and never what the value was. */
[[nodiscard]] inline std::optional<std::string> username_problem(const std::string& username) {
    if (username.size() < core::kMinUsernameLength || username.size() > core::kMaxUsernameLength) {
        return fmt::format("Telegram wants {} to {} characters", core::kMinUsernameLength, core::kMaxUsernameLength);
    }
    const auto usable = [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || byte == '_';
    };
    if (!std::ranges::all_of(username, usable)) return std::string{"only letters, digits and _ are allowed"};
    if (std::isdigit(static_cast<unsigned char>(username.front())) != 0) {
        return std::string{"it cannot start with a digit"};
    }
    return std::nullopt;
}

/* A bio's length and its one shape rule, no line feed. An empty bio is valid: it clears the one the account has. */
[[nodiscard]] inline std::optional<std::string> bio_problem(const std::string& bio) {
    if (code_points(bio) > core::kMaxBioLength) {
        return fmt::format("Telegram wants at most {} characters", core::kMaxBioLength);
    }
    if (bio.find_first_of("\r\n") != std::string::npos) return std::string{"a bio carries no line feed"};
    return std::nullopt;
}

/* A message's new text, refused before anything is built: it must say something — Telegram reads an empty text as
   "delete the message" for an edit — and stay inside Telegram's own bound. */
[[nodiscard]] inline std::optional<std::string> text_problem(const std::string& text) {
    if (text.empty()) return std::string{"a message's text cannot be empty"};
    if (code_points(text) > core::kMaxMessageTextLength) {
        return fmt::format("Telegram wants at most {} characters", core::kMaxMessageTextLength);
    }
    return std::nullopt;
}

/* The one local file a transfer names: it must exist, be a regular file and be at most `cap` bytes, and the refusal
   says which check failed and never the path. The answer is the file's own size — what the transfer reports and counts —
   and TDLib checks the same file again on its side: one that changes or vanishes between the two is its refusal, never a
   wrong transfer. */
[[nodiscard]] inline std::expected<std::uint64_t, std::string> local_file_size(const std::string& path,
                                                                               std::uint64_t cap) {
    if (path.empty()) return std::unexpected(std::string{"the command names no file"});
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::exists(status)) {
        return std::unexpected(std::string{"no file at the path the command names"});
    }
    if (!std::filesystem::is_regular_file(status)) {
        return std::unexpected(std::string{"the path the command names is not a regular file"});
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::unexpected(std::string{"no file at the path the command names"});
    if (size > cap)
        return std::unexpected(fmt::format("the file is {} bytes — a transfer holds at most {}", size, cap));
    return static_cast<std::uint64_t>(size);
}

/* A chat's title — the new group's or channel's — refused before one TDLib object is built: it must say something and
   stay inside Telegram's own bound. The title itself is in no answer, no row and no line. */
[[nodiscard]] inline std::optional<std::string> title_problem(const std::string& title) {
    if (title.empty()) return std::string{"a chat's title cannot be empty"};
    if (code_points(title) > core::kMaxChatTitleLength) {
        return fmt::format("Telegram wants at most {} characters", core::kMaxChatTitleLength);
    }
    return std::nullopt;
}

/* The users one creation starts with: each a real user id, and at most kMaxGroupInvitees of them — a command writes one
   roster, never a walk of the account's contacts. None is valid: a group of the account's own. */
[[nodiscard]] inline std::optional<std::string> invitees_problem(const std::vector<core::UserId>& user_ids) {
    if (user_ids.size() > core::kMaxGroupInvitees) {
        return fmt::format("{} members — a new group starts with at most {}", user_ids.size(), core::kMaxGroupInvitees);
    }
    if (std::ranges::any_of(user_ids, [](core::UserId id) { return id <= 0; })) {
        return std::string{"a user id is positive"};
    }
    return std::nullopt;
}

/* The message ids one operation names, refused before anything is built: one to kMaxMessageIds of them, each a real
   message id, so one command cannot turn into a walk of a chat's history. */
[[nodiscard]] inline std::optional<std::string> ids_problem(const std::vector<core::MessageId>& ids) {
    if (ids.empty() || ids.size() > core::kMaxMessageIds) {
        return fmt::format("{} message(s) — an operation names 1..{}", ids.size(), core::kMaxMessageIds);
    }
    if (std::ranges::any_of(ids, [](core::MessageId id) { return id <= 0; })) {
        return std::string{"a message id is positive"};
    }
    return std::nullopt;
}

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_MANAGEMENT_VALUE_CHECKS_HPP
