/** @file image.cpp The image section: its field map and key table, the endpoint pre-check that names the key, and the
    rules validate_config() reports for the generator's two directories */

#include "core/config/image.hpp"

#include "config/address_json.hpp"
#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <array>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ImageConfig, endpoint, workflow_dir, output_dir, submit_timeout_sec)

namespace {

constexpr auto kImageKeys =
    std::to_array<std::string_view>({"endpoint", "workflow_dir", "output_dir", "submit_timeout_sec"});
constexpr auto kImageIntegers =
    std::to_array<config_detail::IntegralField>({{.path = "/submit_timeout_sec", .min = 1, .max = 600}});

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
        if (auto bad = first_bad_integer(*section, "image.", kImageIntegers); !bad.empty()) {
            return std::unexpected(std::move(bad));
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
    if (cfg.submit_timeout_sec < 1) return "image.submit_timeout_sec must be >= 1";
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
