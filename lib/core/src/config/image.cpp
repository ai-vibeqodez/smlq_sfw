/** @file image.cpp The image section: its field map and key table, the endpoint pre-check that names the key, and the
    rules validate_config() reports for the generator's two directories */

#include "core/config/image.hpp"

#include "config/address_json.hpp"
#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cctype>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ImageConfig, endpoint, workflow_dir, output_dir)

namespace {

constexpr auto kImageKeys = std::to_array<std::string_view>({"endpoint", "workflow_dir", "output_dir"});

/* The two directories are logged in the start-up record, so a control byte in one would forge a log line; a space is
   a legal character of a path and is left alone. */
bool has_control_byte(std::string_view text) {
    return std::ranges::any_of(text, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::iscntrl(byte) != 0;
    });
}

} // namespace

namespace config_detail {

std::expected<ImageConfig, std::string> parse_image(const nlohmann::json& doc) {
    const auto section = doc.find("image");
    if (section == doc.end()) return ImageConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "image.", kImageKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        /* The address is checked while the document is still JSON, so the message names the key; the type would reject
           the same text later, where the throw cannot. */
        const auto* endpoint = value_at(*section, "/endpoint");
        if (endpoint != nullptr && endpoint->is_string()) {
            if (auto parsed = Endpoint::parse(endpoint->get<std::string>()); !parsed) {
                return std::unexpected(fmt::format("image.endpoint {}", parsed.error()));
            }
        }
    }
    return decode<ImageConfig>(*section);
}

std::string validate_image(const ImageConfig& cfg) {
    /* The same rules for a Config built in code, which a test or a future host may do. */
    if (auto parsed = Endpoint::parse(cfg.endpoint.str()); !parsed) {
        return fmt::format("image.endpoint {}", parsed.error());
    }
    if (cfg.workflow_dir.empty()) return "image.workflow_dir must be non-empty";
    if (cfg.output_dir.empty()) return "image.output_dir must be non-empty";
    if (has_control_byte(cfg.workflow_dir)) return "image.workflow_dir must carry no control bytes";
    if (has_control_byte(cfg.output_dir)) return "image.output_dir must carry no control bytes";
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
