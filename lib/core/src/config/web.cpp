/** @file web.cpp The web section: its field map and key table, the address pre-check that names each feed by its
    index, and the rules validate_config() reports for the feeds and the three bounds */

#include "core/config/web.hpp"

#include "config/json_support.hpp"
#include "config/sections.hpp"
#include "core/web/web_url.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(WebConfig, enabled, feeds, fetch_timeout_sec, max_body_bytes,
                                                dedup_minutes)

namespace {

constexpr auto kWebKeys =
    std::to_array<std::string_view>({"enabled", "feeds", "fetch_timeout_sec", "max_body_bytes", "dedup_minutes"});
constexpr auto kWebIntegers = std::to_array<config_detail::IntegralField>(
    {{.path = "/fetch_timeout_sec", .min = 1, .max = std::numeric_limits<std::uint32_t>::max()},
     {.path = "/max_body_bytes", .min = 1, .max = std::numeric_limits<std::int64_t>::max()},
     {.path = "/dedup_minutes", .min = 1, .max = std::numeric_limits<std::uint32_t>::max()}});

/* The first feed whose text is not a public HTTPS address, named by its index: the message carries the rule and never
   the text, because an address may carry a credential in its query. An entry that is not a string is left to the
   macros, which report its type. */
std::string first_bad_feed(const nlohmann::json& feeds) {
    if (!feeds.is_array()) return {};
    for (std::size_t index = 0; index < feeds.size(); ++index) {
        const auto& entry = feeds.at(index);
        if (!entry.is_string()) continue;
        if (auto parsed = web::WebUrl::parse(entry.get<std::string>()); !parsed) {
            return fmt::format("web.feeds[{}] {}", index, parsed.error());
        }
    }
    return {};
}

} // namespace

namespace config_detail {

std::expected<WebConfig, std::string> parse_web(const nlohmann::json& doc) {
    const auto section = doc.find("web");
    if (section == doc.end()) return WebConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "web.", kWebKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        /* The feeds are checked while the document is still JSON, so the message names the key; the type would
           refuse the same text later, where the throw cannot. They are checked whether or not web is enabled. */
        if (const auto* feeds = value_at(*section, "/feeds"); feeds != nullptr) {
            if (auto bad = first_bad_feed(*feeds); !bad.empty()) return std::unexpected(std::move(bad));
        }
        if (auto bad = first_bad_integer(*section, "web.", kWebIntegers); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
    }
    return decode<WebConfig>(*section);
}

std::string validate_web(const WebConfig& cfg) {
    /* The same rules for a Config built in code, which a test or a future host may do: the file's own check runs
       while the document is still JSON, above. */
    for (std::size_t index = 0; index < cfg.feeds.size(); ++index) {
        if (auto parsed = web::WebUrl::parse(cfg.feeds.at(index)); !parsed) {
            return fmt::format("web.feeds[{}] {}", index, parsed.error());
        }
    }
    if (cfg.fetch_timeout_sec == 0) return "web.fetch_timeout_sec must be > 0";
    if (cfg.max_body_bytes == 0) return "web.max_body_bytes must be > 0";
    if (cfg.dedup_minutes == 0) return "web.dedup_minutes must be > 0";
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
