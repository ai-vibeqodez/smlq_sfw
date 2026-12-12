/** @file json_support.cpp The shared helpers behind the section parsers: value lookup, the unknown-key walk and the
    integral-range check. Private to core/src/config/. */

#include "config/json_support.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core::config_detail {

const nlohmann::json* value_at(const nlohmann::json& object, std::string_view path) {
    /* contains() walks the pointer without throwing; find() takes no pointer — it would read the path as one key. */
    const nlohmann::json::json_pointer pointer{std::string{path}};
    return object.contains(pointer) ? &object.at(pointer) : nullptr;
}

std::string first_unknown_key(const nlohmann::json& object, std::string_view prefix,
                              std::span<const std::string_view> keys) {
    for (auto entry = object.begin(); entry != object.end(); ++entry) {
        if (std::ranges::find(keys, entry.key()) == keys.end()) return fmt::format("{}{}", prefix, entry.key());
    }
    return {};
}

std::string first_bad_integer(const nlohmann::json& object, std::string_view prefix,
                              std::span<const IntegralField> fields) {
    for (const auto& field : fields) {
        const auto* value = value_at(object, field.path);
        if (value == nullptr || !value->is_number()) continue;
        /* The path is a JSON pointer relative to the section ("/api_id"); the message names the key in full. */
        auto path = std::string{field.path};
        std::ranges::replace(path, '/', '.');
        if (path.starts_with('.')) path.erase(0, 1);
        const auto name = fmt::format("{}{}", prefix, path);
        if (value->is_number_float()) return fmt::format("{} must be an integer (no fraction or exponent)", name);
        bool outside = false;
        if (value->is_number_unsigned()) {
            /* nlohmann reads a non-negative integer as unsigned, so a positive floor can be under it too — a floor
               of zero or below cannot. A value past int64 is read as unsigned the same way, so reading it back as
               int64 would wrap rather than compare. */
            const auto raw = value->get<std::uint64_t>();
            outside = std::cmp_greater(raw, field.max) || (field.min > 0 && std::cmp_less(raw, field.min));
        } else {
            const auto number = value->get<std::int64_t>();
            outside = number < field.min || number > field.max;
        }
        if (outside) return fmt::format("{} must be between {} and {}", name, field.min, field.max);
    }
    return {};
}

bool has_control_byte(std::string_view text) {
    return std::ranges::any_of(text, [](char c) { return std::iscntrl(static_cast<unsigned char>(c)) != 0; });
}

} // namespace aw::smlq_sfw::core::config_detail
