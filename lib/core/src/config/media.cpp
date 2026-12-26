/** @file media.cpp The media section: its field maps and key tables, the endpoint pre-check that names the key, and
    the rules validate_config() reports for it */

#include "core/config/media.hpp"

#include "config/json_support.hpp"
#include "config/sections.hpp"

#include "core/config/address.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MediaTranscriptionConfig, endpoint, model)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MediaConfig, transcription, max_file_bytes, voice_max_seconds,
                                                vision_enabled, analyse_contacts, max_image_bytes,
                                                description_max_chars, vision_model)

namespace {

constexpr auto kMediaKeys =
    std::to_array<std::string_view>({"transcription", "max_file_bytes", "voice_max_seconds", "vision_enabled",
                                     "analyse_contacts", "max_image_bytes", "description_max_chars", "vision_model"});
constexpr auto kTranscriptionKeys = std::to_array<std::string_view>({"endpoint", "model"});
constexpr auto kMediaIntegers = std::to_array<config_detail::IntegralField>(
    {{.path = "/max_file_bytes", .min = 1, .max = std::numeric_limits<std::int64_t>::max()},
     /* A note of 0 s is a typo rather than a configuration: the feature's off switch is the empty endpoint. */
     {.path = "/voice_max_seconds", .min = 1, .max = std::numeric_limits<std::int32_t>::max()},
     /* An image cap of 0 is the same kind of typo: seeing's off switch is `vision_enabled`. */
     {.path = "/max_image_bytes", .min = 1, .max = std::numeric_limits<std::int64_t>::max()},
     /* The range is the uint32 it decodes into: left to the decoder alone, 4294967297 would load as the cap 1. */
     {.path = "/description_max_chars", .min = 1, .max = std::numeric_limits<std::uint32_t>::max()}});

} // namespace

namespace config_detail {

std::expected<MediaConfig, std::string> parse_media(const nlohmann::json& doc) {
    const auto section = doc.find("media");
    if (section == doc.end()) return MediaConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "media.", kMediaKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        if (const auto* transcription = value_at(*section, "/transcription");
            transcription != nullptr && transcription->is_object()) {
            if (auto unknown = first_unknown_key(*transcription, "media.transcription.", kTranscriptionKeys);
                !unknown.empty()) {
                return std::unexpected(fmt::format("unknown key '{}'", unknown));
            }
        }
        /* An empty endpoint is the feature off and has no shape to check; a written one is the same base URL
           a provider endpoint is, so a typo is refused here instead of by the first request. */
        if (const auto* endpoint = value_at(*section, "/transcription/endpoint");
            endpoint != nullptr && endpoint->is_string() && !endpoint->get<std::string>().empty()) {
            if (auto parsed = Endpoint::parse(endpoint->get<std::string>()); !parsed) {
                return std::unexpected(fmt::format("media.transcription.endpoint {}", parsed.error()));
            }
        }
        if (auto bad = first_bad_integer(*section, "media.", kMediaIntegers); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
    }
    return decode<MediaConfig>(*section);
}

std::string validate_media(const MediaConfig& cfg) {
    /* The same rules for a Config built in code, which a test or a future host may do: the file's own check runs
       while the document is still JSON, above. */
    if (cfg.max_file_bytes == 0) return "media.max_file_bytes must be > 0";
    if (cfg.voice_max_seconds < 1) return "media.voice_max_seconds must be >= 1";
    if (cfg.max_image_bytes == 0) return "media.max_image_bytes must be > 0";
    if (cfg.description_max_chars == 0) return "media.description_max_chars must be > 0";
    if (!cfg.transcription.endpoint.empty()) {
        if (auto parsed = Endpoint::parse(cfg.transcription.endpoint); !parsed) {
            return fmt::format("media.transcription.endpoint {}", parsed.error());
        }
        /* Off is the empty endpoint, so a model is asked for only where hearing is on: a config that keeps the feature
           off carries no model it never sends. */
        if (cfg.transcription.model.empty()) return "media.transcription.model must be non-empty";
    }
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
