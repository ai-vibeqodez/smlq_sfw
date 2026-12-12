/** @file voice.cpp The voice section: its field map and key table, the address pre-check that names the key, and the
    rules validate_config() reports for the engine, the text bound and the cache */

#include "core/config/voice.hpp"

#include "config/address_json.hpp"
#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(VoiceConfig, enabled, engine, endpoint, max_chars, cache_dir,
                                                cache_max_entries, cache_max_bytes)

namespace {

constexpr auto kVoiceKeys = std::to_array<std::string_view>(
    {"enabled", "engine", "endpoint", "max_chars", "cache_dir", "cache_max_entries", "cache_max_bytes"});
constexpr auto kVoiceIntegers = std::to_array<config_detail::IntegralField>(
    {{.path = "/max_chars", .min = 1, .max = std::numeric_limits<std::uint32_t>::max()},
     /* A cache of no notes or of no bytes is a typo rather than a configuration: its off switch is the empty
        `cache_dir`. */
     {.path = "/cache_max_entries", .min = 1, .max = std::numeric_limits<std::uint32_t>::max()},
     {.path = "/cache_max_bytes", .min = 1, .max = std::numeric_limits<std::int64_t>::max()}});

} // namespace

namespace config_detail {

std::expected<VoiceConfig, std::string> parse_voice(const nlohmann::json& doc) {
    const auto section = doc.find("voice");
    if (section == doc.end()) return VoiceConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "voice.", kVoiceKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        /* The address is checked while the document is still JSON, so the message names the key; the type would
           refuse the same text later, where the throw cannot. It is checked whether or not voice is enabled. */
        if (const auto* endpoint = value_at(*section, "/endpoint"); endpoint != nullptr && endpoint->is_string()) {
            if (auto parsed = TcpEndpoint::parse(endpoint->get<std::string>()); !parsed) {
                return std::unexpected(fmt::format("voice.endpoint {}", parsed.error()));
            }
        }
        if (auto bad = first_bad_integer(*section, "voice.", kVoiceIntegers); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
    }
    return decode<VoiceConfig>(*section);
}

std::string validate_voice(const VoiceConfig& cfg) {
    /* The same rules for a Config built in code, which a test or a future host may do: the file's own check runs
       while the document is still JSON, above. */
    if (cfg.engine != "piper") return "voice.engine must be piper";
    if (auto parsed = TcpEndpoint::parse(cfg.endpoint.str()); !parsed) {
        return fmt::format("voice.endpoint {}", parsed.error());
    }
    if (cfg.max_chars == 0) return "voice.max_chars must be > 0";
    if (config_detail::has_control_byte(cfg.cache_dir)) return "voice.cache_dir must carry no control bytes";
    if (cfg.cache_max_entries == 0) return "voice.cache_max_entries must be > 0";
    if (cfg.cache_max_bytes == 0) return "voice.cache_max_bytes must be > 0";
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
