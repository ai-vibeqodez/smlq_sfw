/** @file llm.cpp The llm and http_mock sections: their nlohmann field maps and key tables, the endpoint pre-checks
    that name the key, and the rules validate_config() reports for the reply and embedding servers. */

#include "core/config/llm.hpp"

#include "config/address_json.hpp"
#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::core {

/* nlohmann's WITH_DEFAULT macro cannot hold std::optional, so the provider's own decoder leaves an absent or null
   dimension unset and lets the document's other fields decode as usual. */
// NOLINTNEXTLINE(misc-use-internal-linkage) — nlohmann's adl_serializer finds it through ProviderConfig's namespace.
void from_json(const nlohmann::json& j, ProviderConfig& provider) {
    provider.name = j.value("name", std::string{});
    provider.endpoint = j.value("endpoint", std::string{});
    provider.api_key = j.value("api_key", std::string{});
    provider.model = j.value("model", std::string{});
    const auto optional_integer = [&j](const char* key) -> std::optional<std::int64_t> {
        if (!j.contains(key) || j.at(key).is_null()) return std::nullopt;
        return j.at(key).get<std::int64_t>();
    };
    if (j.contains("dimension") && !j.at("dimension").is_null()) {
        provider.dimension = j.at("dimension").get<std::int32_t>();
    }
    provider.daily_token_cap = optional_integer("daily_token_cap");
    provider.daily_cost_micros = optional_integer("daily_cost_micros");
    provider.input_cost_micros_per_mtok = optional_integer("input_cost_micros_per_mtok");
    provider.output_cost_micros_per_mtok = optional_integer("output_cost_micros_per_mtok");
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LlmToolsConfig, max_rounds)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LlmConfig, providers, embedding_providers, system_prompt, use_mock,
                                                rerank_endpoint, rerank_model, tools, min_timeout_sec)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(HttpMockConfig, endpoint)

namespace {

constexpr auto kLlmKeys =
    std::to_array<std::string_view>({"providers", "embedding_providers", "system_prompt", "use_mock", "rerank_endpoint",
                                     "rerank_model", "tools", "min_timeout_sec"});
constexpr auto kProviderKeys =
    std::to_array<std::string_view>({"name", "endpoint", "api_key", "model", "dimension", "daily_token_cap",
                                     "daily_cost_micros", "input_cost_micros_per_mtok", "output_cost_micros_per_mtok"});
constexpr auto kLlmToolKeys = std::to_array<std::string_view>({"max_rounds"});
constexpr auto kHttpMockKeys = std::to_array<std::string_view>({"endpoint"});
constexpr auto kProviderIntegers = std::to_array<config_detail::IntegralField>(
    {{.path = "/dimension", .min = 1, .max = std::numeric_limits<std::int32_t>::max()},
     {.path = "/daily_token_cap", .min = 0, .max = std::numeric_limits<std::int64_t>::max()},
     {.path = "/daily_cost_micros", .min = 0, .max = std::numeric_limits<std::int64_t>::max()},
     {.path = "/input_cost_micros_per_mtok", .min = 0, .max = std::numeric_limits<std::int64_t>::max()},
     {.path = "/output_cost_micros_per_mtok", .min = 0, .max = std::numeric_limits<std::int64_t>::max()}});
constexpr auto kLlmIntegers = std::to_array<config_detail::IntegralField>(
    {/* One round is a plain reply and sixteen is already a broken model; the loop's own 90 s bounds a runaway
        anyway, so this is the operator's ceiling, not the safety net. */
     {.path = "/tools/max_rounds", .min = 1, .max = 16},
     {.path = "/min_timeout_sec", .min = 0, .max = 3600}});

/* The five settings the arrays replaced. A legacy key is refused with its replacement named, so an operator holding
   an old file is told what to edit instead of seeing only that the key is unknown. */
constexpr auto kLegacyLlmKeys = std::to_array<std::pair<std::string_view, std::string_view>>(
    {{"endpoint", "llm.providers[].endpoint"},
     {"model", "llm.providers[].model"},
     {"embedding_endpoint", "llm.embedding_providers[].endpoint"},
     {"embedding_model", "llm.embedding_providers[].model"},
     {"embedding_dimension", "llm.embedding_providers[].dimension"}});

/* Names the endpoint setting the document holds when its own parser rejects it; empty otherwise. The type would
   reject it too, but only once the DOM is decoded, where the throw cannot name the key. */
std::string first_bad_endpoint(const nlohmann::json& section, const char* pointer, const char* key) {
    const auto* value = config_detail::value_at(section, pointer);
    if (value == nullptr || !value->is_string()) return {};
    if (auto parsed = Endpoint::parse(value->get<std::string>()); !parsed)
        return fmt::format("{} {}", key, parsed.error());
    return {};
}

/* The arrays are checked entry by entry while the document is JSON: the unknown key path and the integer rule need
   the index to name the provider, and the decoder would otherwise see a fractional dimension and truncate it. */
std::string first_bad_provider(const nlohmann::json& section, const char* pointer, const char* key) {
    const auto* providers = config_detail::value_at(section, pointer);
    if (providers == nullptr || !providers->is_array()) return {};
    for (std::size_t index = 0; index < providers->size(); ++index) {
        const auto& provider = providers->at(index);
        if (!provider.is_object()) continue;
        const auto indexed = fmt::format("llm.{}[{}].", key, index);
        if (auto unknown = config_detail::first_unknown_key(provider, indexed, kProviderKeys); !unknown.empty()) {
            return fmt::format("unknown key '{}'", unknown);
        }
        if (auto bad = config_detail::first_bad_integer(provider, indexed, kProviderIntegers); !bad.empty()) return bad;
    }
    return {};
}

bool valid_provider_name(std::string_view name) {
    if (name.empty() || name.size() > 32) return false;
    return std::ranges::all_of(name,
                               [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

} // namespace

namespace config_detail {

std::expected<LlmConfig, std::string> parse_llm(const nlohmann::json& doc) {
    const auto section = doc.find("llm");
    if (section == doc.end()) return LlmConfig{};
    if (section->is_object()) {
        for (const auto& [legacy, replacement] : kLegacyLlmKeys) {
            if (section->contains(legacy)) {
                return std::unexpected(fmt::format("llm.{} was replaced by {}", legacy, replacement));
            }
        }
        if (auto unknown = first_unknown_key(*section, "llm.", kLlmKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        if (auto bad = first_bad_provider(*section, "/providers", "providers"); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
        if (auto bad = first_bad_provider(*section, "/embedding_providers", "embedding_providers"); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
        if (const auto* endpoint = config_detail::value_at(*section, "/rerank_endpoint");
            endpoint != nullptr && endpoint->is_string() && !endpoint->get<std::string>().empty()) {
            if (auto parsed = Endpoint::parse(endpoint->get<std::string>()); !parsed) {
                return std::unexpected(fmt::format("llm.rerank_endpoint {}", parsed.error()));
            }
        }
        if (const auto* tools = config_detail::value_at(*section, "/tools"); tools != nullptr && tools->is_object()) {
            if (auto unknown = first_unknown_key(*tools, "llm.tools.", kLlmToolKeys); !unknown.empty()) {
                return std::unexpected(fmt::format("unknown key '{}'", unknown));
            }
        }
        if (auto bad = first_bad_integer(*section, "llm.", kLlmIntegers); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
    }
    return decode<LlmConfig>(*section);
}

std::expected<HttpMockConfig, std::string> parse_http_mock(const nlohmann::json& doc) {
    const auto section = doc.find("http_mock");
    if (section == doc.end()) return HttpMockConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "http_mock.", kHttpMockKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        if (auto bad = first_bad_endpoint(*section, "/endpoint", "http_mock.endpoint"); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
    }
    return decode<HttpMockConfig>(*section);
}

namespace {

std::string validate_provider_list(const std::vector<ProviderConfig>& providers, std::string_view key, bool embedding,
                                   std::vector<std::string_view>& seen) {
    if (providers.empty() || providers.size() > 8) {
        return fmt::format("{} must hold 1..8 entries", key);
    }
    for (std::size_t index = 0; index < providers.size(); ++index) {
        const auto& provider = providers.at(index);
        const auto prefix = fmt::format("{}[{}]", key, index);
        if (!valid_provider_name(provider.name)) {
            return fmt::format("{}.name must be 1..32 characters of lowercase [a-z0-9-]", prefix);
        }
        if (std::ranges::find(seen, provider.name) != seen.end()) {
            return fmt::format("{}.name is not unique", prefix);
        }
        seen.push_back(provider.name);
        if (auto parsed = Endpoint::parse(provider.endpoint); !parsed) {
            return fmt::format("{}.endpoint {}", prefix, parsed.error());
        }
        if (config_detail::has_control_byte(provider.api_key)) {
            return fmt::format("{}.api_key must carry no control byte", prefix);
        }
        if (provider.model.empty()) return fmt::format("{}.model must be non-empty", prefix);
        if (provider.dimension) {
            if (!embedding) return fmt::format("{}.dimension is only for an embedding provider", prefix);
            if (*provider.dimension <= 0) return fmt::format("{}.dimension must be > 0", prefix);
        }
        const auto non_negative = [&prefix](std::optional<std::int64_t> value, std::string_view field) {
            if (value && *value < 0) return fmt::format("{}.{} must be >= 0", prefix, field);
            return std::string{};
        };
        if (auto msg = non_negative(provider.daily_token_cap, "daily_token_cap"); !msg.empty()) return msg;
        if (auto msg = non_negative(provider.daily_cost_micros, "daily_cost_micros"); !msg.empty()) return msg;
        if (auto msg = non_negative(provider.input_cost_micros_per_mtok, "input_cost_micros_per_mtok"); !msg.empty())
            return msg;
        if (auto msg = non_negative(provider.output_cost_micros_per_mtok, "output_cost_micros_per_mtok"); !msg.empty())
            return msg;
    }
    return {};
}

} // namespace

std::string validate_llm(const LlmConfig& cfg) {
    /* An empty prompt would make the model a bare completions endpoint with no character — the one reply the product
     * cannot give. Whitespace is not second-guessed: an operator who wants a minimal prompt may write one. */
    if (cfg.system_prompt.empty()) return "llm.system_prompt must be non-empty";
    std::vector<std::string_view> seen;
    seen.reserve(cfg.providers.size() + cfg.embedding_providers.size());
    if (auto msg = validate_provider_list(cfg.providers, "llm.providers", false, seen); !msg.empty()) return msg;
    if (auto msg = validate_provider_list(cfg.embedding_providers, "llm.embedding_providers", true, seen);
        !msg.empty()) {
        return msg;
    }
    if (!cfg.rerank_endpoint.empty()) {
        if (auto parsed = Endpoint::parse(cfg.rerank_endpoint); !parsed) {
            return fmt::format("llm.rerank_endpoint {}", parsed.error());
        }
        if (cfg.rerank_model.empty()) return "llm.rerank_model must be non-empty";
    }
    /* The integral bound is checked while the DOM is still JSON (parse_llm); this is the same rule for a Config
       built in code, which the tests and a future host may do. */
    if (cfg.tools.max_rounds < 1) return "llm.tools.max_rounds must be >= 1";
    if (cfg.min_timeout_sec < 0) return "llm.min_timeout_sec must be >= 0";
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
