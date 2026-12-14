/** @file config.cpp The root of the config: the root-key table, the two root scalars, the document's parse/validate
    order, the file loader and the one-level `extends` merge. The sections themselves are parsed and validated next to
    their structs. */

#include "core/config.hpp"

#include "config/json_support.hpp"
#include "config/sections.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <iterator>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

namespace {

constexpr auto kRootKeys = std::to_array<std::string_view>(
    {"telegram", "llm", "http_mock", "logging", "storage", "facts", "brain", "quiet_hours", "proactive", "presence",
     "media", "image", "voice", "web", "mcp", "telemetry_enabled", "metrics_bind"});

/* The one root key that is not a setting: the loader merges the named file under the selected one and drops the key
   before validation, so it never reaches a section. */
constexpr std::string_view kExtendsKey = "extends";

Error invalid(std::string message) {
    return {ErrorCode::config_invalid, std::move(message)};
}

/* The two root scalars, beside the sections: `telemetry_enabled` is a boolean and `metrics_bind` is the checked
   address type, which has no empty value and is therefore built from its string here. */
std::expected<bool, Error> parse_telemetry_enabled(const nlohmann::json& doc) {
    const auto entry = doc.find("telemetry_enabled");
    if (entry == doc.end()) return true;
    auto value = config_detail::decode<bool>(*entry);
    if (!value) return std::unexpected(invalid(std::move(value.error())));
    return *value;
}

std::expected<MetricsBind, Error> parse_metrics_bind(const nlohmann::json& doc) {
    const auto entry = doc.find("metrics_bind");
    if (entry == doc.end()) return MetricsBind::parse("127.0.0.1:9090").value();
    if (!entry->is_string())
        return std::unexpected(invalid("wrong field type: metrics_bind must be a host:port string"));
    auto parsed = MetricsBind::parse(entry->get<std::string>());
    if (!parsed) return std::unexpected(invalid(fmt::format("metrics_bind {}", parsed.error())));
    return std::move(*parsed);
}

/* The document's sections and scalars, without the root-key walk and without a file name: the loader checks each
   file's keys itself, and parse_config() checks the one document it was handed. */
std::expected<Config, Error> parse_document(const nlohmann::json& doc) {
    Config cfg;
    auto telegram = config_detail::parse_telegram(doc);
    if (!telegram) return std::unexpected(invalid(std::move(telegram.error())));
    auto llm = config_detail::parse_llm(doc);
    if (!llm) return std::unexpected(invalid(std::move(llm.error())));
    auto http_mock = config_detail::parse_http_mock(doc);
    if (!http_mock) return std::unexpected(invalid(std::move(http_mock.error())));
    auto storage = config_detail::parse_storage(doc);
    if (!storage) return std::unexpected(invalid(std::move(storage.error())));
    auto logging = config_detail::parse_logging(doc);
    if (!logging) return std::unexpected(invalid(std::move(logging.error())));
    auto facts = config_detail::parse_facts(doc);
    if (!facts) return std::unexpected(invalid(std::move(facts.error())));
    auto brain = config_detail::parse_brain(doc);
    if (!brain) return std::unexpected(invalid(std::move(brain.error())));
    auto quiet_hours = config_detail::parse_quiet_hours(doc);
    if (!quiet_hours) return std::unexpected(invalid(std::move(quiet_hours.error())));
    auto proactive = config_detail::parse_proactive(doc);
    if (!proactive) return std::unexpected(invalid(std::move(proactive.error())));
    auto presence = config_detail::parse_presence(doc);
    if (!presence) return std::unexpected(invalid(std::move(presence.error())));
    auto media = config_detail::parse_media(doc);
    if (!media) return std::unexpected(invalid(std::move(media.error())));
    auto image = config_detail::parse_image(doc);
    if (!image) return std::unexpected(invalid(std::move(image.error())));
    auto voice = config_detail::parse_voice(doc);
    if (!voice) return std::unexpected(invalid(std::move(voice.error())));
    auto web = config_detail::parse_web(doc);
    if (!web) return std::unexpected(invalid(std::move(web.error())));
    auto mcp = config_detail::parse_mcp(doc);
    if (!mcp) return std::unexpected(invalid(std::move(mcp.error())));
    auto telemetry_enabled = parse_telemetry_enabled(doc);
    if (!telemetry_enabled) return std::unexpected(std::move(telemetry_enabled.error()));
    auto metrics_bind = parse_metrics_bind(doc);
    if (!metrics_bind) return std::unexpected(std::move(metrics_bind.error()));

    cfg.telegram = std::move(*telegram);
    cfg.llm = std::move(*llm);
    cfg.http_mock = std::move(*http_mock);
    cfg.storage = std::move(*storage);
    cfg.logging = std::move(*logging);
    cfg.facts = *facts;
    cfg.brain = *brain;
    cfg.quiet_hours = *quiet_hours;
    cfg.proactive = *proactive;
    cfg.presence = *presence;
    cfg.media = std::move(*media);
    cfg.image = std::move(*image);
    cfg.voice = std::move(*voice);
    cfg.web = std::move(*web);
    cfg.mcp = std::move(*mcp);
    cfg.telemetry_enabled = *telemetry_enabled;
    cfg.metrics_bind = std::move(*metrics_bind);
    if (auto msg = validate_config(cfg); !msg.empty()) {
        return std::unexpected(Error(ErrorCode::config_invalid, std::move(msg)));
    }
    return cfg;
}

/* The file name every error of one document carries; parse_config() has none. */
std::expected<Config, Error> parse_named(const nlohmann::json& doc, const std::string& name) {
    auto cfg = parse_document(doc);
    if (cfg) return cfg;
    cfg.error().message = fmt::format("{}: {}", name, cfg.error().message);
    return cfg;
}

/* One JSON document read whole: its size is the first bound, the parse allows no exceptions, and the root is an
   object. Errors name the file, so a base file reports itself, never the file that extended it. */
std::expected<nlohmann::json, Error> read_document(const std::filesystem::path& path) {
    const auto name = path.string();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(Error(ErrorCode::config_read_fail, fmt::format("cannot read config file '{}'", name)));
    }
    std::error_code size_error;
    const auto size = std::filesystem::file_size(path, size_error);
    if (!size_error && size > kMaxConfigFileBytes) {
        return std::unexpected(
            Error(ErrorCode::config_read_fail, fmt::format("config file '{}' is {} bytes, over the {}-byte ceiling",
                                                           name, size, kMaxConfigFileBytes)));
    }
    try {
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        auto doc = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
        if (doc.is_discarded()) {
            return std::unexpected(
                Error(ErrorCode::config_parse_fail, fmt::format("{}: config is not valid JSON", name)));
        }
        if (!doc.is_object()) {
            return std::unexpected(
                Error(ErrorCode::config_invalid, fmt::format("{}: config root must be a JSON object", name)));
        }
        return doc;
    } catch (const std::bad_alloc&) {
        return std::unexpected(
            Error(ErrorCode::config_read_fail, fmt::format("config file '{}' is too large to load", name)));
    } catch (const std::length_error&) {
        return std::unexpected(
            Error(ErrorCode::config_read_fail, fmt::format("config file '{}' is too large to load", name)));
    }
}

/* The root keys of one document. Nested keys are the sections' own check, so only the root is walked here. */
std::expected<void, Error> check_keys(const nlohmann::json& doc, const std::string& name) {
    if (auto unknown = config_detail::first_unknown_key(doc, "", kRootKeys); !unknown.empty()) {
        return std::unexpected(invalid(fmt::format("{}: unknown key '{}'", name, unknown)));
    }
    return {};
}

} // namespace

std::string validate_config(const Config& cfg) {
    if (auto msg = config_detail::validate_telegram(cfg.telegram); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_llm(cfg.llm); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_storage(cfg.storage); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_logging(cfg.logging); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_facts(cfg.facts); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_quiet_hours(cfg.quiet_hours); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_proactive(cfg.proactive); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_presence(cfg.presence); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_media(cfg.media); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_image(cfg.image); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_voice(cfg.voice); !msg.empty()) return msg;
    if (auto msg = config_detail::validate_web(cfg.web); !msg.empty()) return msg;
    return config_detail::validate_mcp(cfg.mcp);
}

std::expected<Config, Error> parse_config(std::string_view json_text) {
    /* core may not link platform, so the wipe primitive is out of reach here: the JSON text and the DOM's copies of
       the secrets are freed unwiped. */
    /* ponytail: the DOM and the file text keep unwiped secret copies — read the file in app or grant the edge */
    using nlohmann::json;
    const json doc = json::parse(json_text, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) {
        return std::unexpected(Error(ErrorCode::config_parse_fail, "config is not valid JSON"));
    }
    if (!doc.is_object()) {
        return std::unexpected(Error(ErrorCode::config_invalid, "config root must be a JSON object"));
    }
    /* A text document has no path, so there is nothing to resolve `extends` against; only load_config_file can. */
    if (doc.contains(kExtendsKey)) {
        return std::unexpected(invalid("extends is resolved only when the config is loaded from a file"));
    }
    /* nlohmann's from_json skips what it is not told to read, so a typo or a setting this build no longer has would
       otherwise take a default in silence; the message names the key by its dot path and never its value. */
    if (auto unknown = config_detail::first_unknown_key(doc, "", kRootKeys); !unknown.empty()) {
        return std::unexpected(Error(ErrorCode::config_invalid, fmt::format("unknown key '{}'", unknown)));
    }
    return parse_document(doc);
}

std::expected<Config, Error> load_config_file(const std::filesystem::path& path) {
    auto child = read_document(path);
    if (!child) return std::unexpected(std::move(child.error()));
    const auto name = path.string();

    std::optional<nlohmann::json> extends;
    if (auto entry = child->find(kExtendsKey); entry != child->end()) {
        extends = *entry;
        child->erase(entry);
    }
    if (!extends) {
        if (auto keys = check_keys(*child, name); !keys) return std::unexpected(std::move(keys.error()));
        return parse_named(*child, name);
    }
    if (!extends->is_string() || extends->get<std::string>().empty()) {
        return std::unexpected(invalid(fmt::format("{}: extends must be a non-empty string", name)));
    }

    /* Relative to the file that names it, never to the working directory: the mount and the checkout agree on the
       pair's layout, not on where the process was started. */
    const std::filesystem::path base_path = path.parent_path() / extends->get<std::string>();
    auto base = read_document(base_path);
    if (!base) return std::unexpected(std::move(base.error()));
    const auto base_name = base_path.string();
    if (base->contains(kExtendsKey)) {
        return std::unexpected(invalid(fmt::format("{}: an extended config cannot extend another file", base_name)));
    }
    if (auto keys = check_keys(*base, base_name); !keys) return std::unexpected(std::move(keys.error()));
    if (auto keys = check_keys(*child, name); !keys) return std::unexpected(std::move(keys.error()));

    /* The base under the child: objects merge key by key, every scalar or array in the child replaces the base's. */
    base->update(*child, /*merge_objects=*/true);
    return parse_named(*base, name);
}

} // namespace aw::smlq_sfw::core
