/** @file llm.cpp The llm and http_mock sections: their nlohmann field maps and key tables, the endpoint pre-checks
    that name the key, and the rules validate_config() reports for the reply and embedding servers. */

#include "core/config/llm.hpp"

#include "config/address_json.hpp"
#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LlmToolsConfig, max_rounds)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LlmConfig, endpoint, model, system_prompt, use_mock, embedding_endpoint,
                                                embedding_model, embedding_dimension, rerank_endpoint, rerank_model,
                                                tools)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(HttpMockConfig, endpoint)

namespace {

constexpr auto kLlmKeys = std::to_array<std::string_view>(
    {"endpoint", "model", "system_prompt", "use_mock", "embedding_endpoint", "embedding_model", "embedding_dimension",
     "rerank_endpoint", "rerank_model", "tools"});
constexpr auto kLlmToolKeys = std::to_array<std::string_view>({"max_rounds"});
constexpr auto kHttpMockKeys = std::to_array<std::string_view>({"endpoint"});
constexpr auto kLlmIntegers = std::to_array<config_detail::IntegralField>(
    {{.path = "/embedding_dimension", .min = 1, .max = std::numeric_limits<std::int32_t>::max()},
     /* One round is a plain reply and sixteen is already a broken model; the loop's own 90 s bounds a runaway
        anyway, so this is the operator's ceiling, not the safety net. */
     {.path = "/tools/max_rounds", .min = 1, .max = 16}});

/* Names the endpoint setting the document holds when its own parser rejects it; empty otherwise. The type would
   reject it too, but only once the DOM is decoded, where the throw cannot name the key. */
std::string first_bad_endpoint(const nlohmann::json& section, const char* pointer, const char* key) {
    const auto* value = config_detail::value_at(section, pointer);
    if (value == nullptr || !value->is_string()) return {};
    if (auto parsed = Endpoint::parse(value->get<std::string>()); !parsed)
        return fmt::format("{} {}", key, parsed.error());
    return {};
}

} // namespace

namespace config_detail {

std::expected<LlmConfig, std::string> parse_llm(const nlohmann::json& doc) {
    const auto section = doc.find("llm");
    if (section == doc.end()) return LlmConfig{};
    if (section->is_object()) {
        if (auto unknown = first_unknown_key(*section, "llm.", kLlmKeys); !unknown.empty()) {
            return std::unexpected(fmt::format("unknown key '{}'", unknown));
        }
        if (auto bad = first_bad_endpoint(*section, "/endpoint", "llm.endpoint"); !bad.empty()) {
            return std::unexpected(std::move(bad));
        }
        if (auto bad = first_bad_endpoint(*section, "/embedding_endpoint", "llm.embedding_endpoint"); !bad.empty()) {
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

std::string validate_llm(const LlmConfig& cfg) {
    if (cfg.model.empty()) return "llm.model must be non-empty";
    /* An empty prompt would make the model a bare completions endpoint with no character — the one reply the product
     * cannot give. Whitespace is not second-guessed: an operator who wants a minimal prompt may write one. */
    if (cfg.system_prompt.empty()) return "llm.system_prompt must be non-empty";
    if (cfg.embedding_model.empty()) return "llm.embedding_model must be non-empty";
    if (!cfg.rerank_endpoint.empty()) {
        if (auto parsed = Endpoint::parse(cfg.rerank_endpoint); !parsed) {
            return fmt::format("llm.rerank_endpoint {}", parsed.error());
        }
        if (cfg.rerank_model.empty()) return "llm.rerank_model must be non-empty";
    }
    /* The integral bound is checked while the DOM is still JSON (parse_llm); this is the same rule for a Config
       built in code, which the tests and a future host may do. */
    if (cfg.embedding_dimension <= 0) return "llm.embedding_dimension must be > 0";
    if (cfg.tools.max_rounds < 1) return "llm.tools.max_rounds must be >= 1";
    return {};
}

} // namespace config_detail

} // namespace aw::smlq_sfw::core
