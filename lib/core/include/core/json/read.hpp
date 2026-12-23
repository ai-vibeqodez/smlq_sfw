/** @file read.hpp read_int64 — the one way a JSON integer that must fit int64 is read: a whole number that fits is
    its value and everything else is empty, so an unsigned past the maximum is never wrapped to a negative */

#ifndef CORE_JSON_READ_HPP
#define CORE_JSON_READ_HPP

/* A server's, a model's and a file's JSON is read through nlohmann, whose is_number_integer() is true of an unsigned
   too: get<std::int64_t>() behind that gate wraps an unsigned above INT64_MAX to a negative. So a JSON integer that
   must be acted on as an int64 — an id, a code, a count — is read through the one reader below, never that way; a
   caller that cannot use it, because it compares or bounds the raw value itself, does so unsigned first. */

#include <cstdint>
#include <limits>
#include <optional>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::core {

/* The value of a JSON number that is a whole number fitting int64, signed or unsigned; empty for anything else — a
   float, which is where nlohmann puts a digit run too long for either of its integer types, an unsigned past
   INT64_MAX, text, null, a flag or a container. The unsigned test comes first because is_number_integer() is true of
   an unsigned as well, and nothing here throws: each read is get_ptr(), which is noexcept, behind its gate, where
   get<>() would reach a throwing branch that same gate makes unreachable. */
[[nodiscard]] inline std::optional<std::int64_t> read_int64(const nlohmann::json& value) noexcept {
    if (value.is_number_unsigned()) {
        const auto* raw = value.get_ptr<const nlohmann::json::number_unsigned_t*>();
        if (*raw > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return std::nullopt;
        return static_cast<std::int64_t>(*raw);
    }
    if (value.is_number_integer()) return *value.get_ptr<const nlohmann::json::number_integer_t*>();
    return std::nullopt;
}

} // namespace aw::smlq_sfw::core

#endif // CORE_JSON_READ_HPP
