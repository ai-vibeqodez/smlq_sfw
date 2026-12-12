/** @file json_support.hpp The JSON helpers every section shares — private to core/src/config/ */

#ifndef CORE_SRC_CONFIG_JSON_SUPPORT_HPP
#define CORE_SRC_CONFIG_JSON_SUPPORT_HPP

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core::config_detail {

/* One integral setting and the range of the C++ type it decodes into. nlohmann's get_arithmetic_value static_casts a
   float (1.9 -> 1) and wraps an integer that does not fit (4294967297 -> 1), so a typo'd id or quota would run as a
   plausible number; the field is checked while it is still JSON, so the message names the key. The path is a JSON
   pointer relative to the section. */
struct IntegralField {
    std::string_view path;
    std::int64_t min;
    std::int64_t max;
};

/* The value at `path`, or nullptr when the object has none. A section that is not an object is left to the macros,
   which report its type. */
[[nodiscard]] const nlohmann::json* value_at(const nlohmann::json& object, std::string_view path);

/* The first key of `object` that is not in `keys`, as a dot path under `prefix`; empty when every key is known. The
   value is never part of the message: an unknown key may carry a secret. A section that is absent or not an object is
   left to the macros, which report its type. */
[[nodiscard]] std::string first_unknown_key(const nlohmann::json& object, std::string_view prefix,
                                            std::span<const std::string_view> keys);

/* Names the first integral field that is not a whole number inside its range; empty when they all are. A value that is
   not a number at all is the macros' own wrong-type error, so it is left there. */
[[nodiscard]] std::string first_bad_integer(const nlohmann::json& object, std::string_view prefix,
                                            std::span<const IntegralField> fields);

/* Whether `text` carries a control byte. A path the start-up record or a failure line names is refused with one, since
   it would forge a log line; a space is a legal character of a path and is left alone. */
[[nodiscard]] bool has_control_byte(std::string_view text);

/* One nlohmann decode with the failure the parser reports: a field of the wrong type names the type error, never a
   throw. The section's own macro must be visible in this translation unit, which is why this is a header template. */
template <typename T>
[[nodiscard]] std::expected<T, std::string> decode(const nlohmann::json& object) {
    try {
        return object.get<T>();
    } catch (const nlohmann::json::exception& e) {
        return std::unexpected(fmt::format("wrong field type: {}", e.what()));
    }
}

} // namespace aw::smlq_sfw::core::config_detail

#endif // CORE_SRC_CONFIG_JSON_SUPPORT_HPP
