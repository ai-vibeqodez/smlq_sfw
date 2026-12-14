/** @file sections.hpp The per-section parse and validate entry points — private to core/src/config/. config.cpp
    calls them in the order a document is checked and a configuration is validated. */

#ifndef CORE_SRC_CONFIG_SECTIONS_HPP
#define CORE_SRC_CONFIG_SECTIONS_HPP

#include "core/config/brain.hpp"
#include "core/config/facts.hpp"
#include "core/config/image.hpp"
#include "core/config/llm.hpp"
#include "core/config/logging.hpp"
#include "core/config/mcp.hpp"
#include "core/config/media.hpp"
#include "core/config/presence.hpp"
#include "core/config/proactive.hpp"
#include "core/config/quiet_hours.hpp"
#include "core/config/storage.hpp"
#include "core/config/telegram.hpp"
#include "core/config/voice.hpp"
#include "core/config/web.hpp"

#include <nlohmann/json.hpp>

#include <expected>
#include <string>

namespace aw::smlq_sfw::core::config_detail {

/* Each parser takes the whole document, finds its own section, checks what the decoder would otherwise take at face
   value and decodes it; a missing section is the struct's defaults. The error is the rule or key, unnamed of the
   section prefix only when the section itself is wrong. */
[[nodiscard]] std::expected<TelegramConfig, std::string> parse_telegram(const nlohmann::json& doc);
[[nodiscard]] std::expected<LlmConfig, std::string> parse_llm(const nlohmann::json& doc);
[[nodiscard]] std::expected<HttpMockConfig, std::string> parse_http_mock(const nlohmann::json& doc);
[[nodiscard]] std::expected<LoggingConfig, std::string> parse_logging(const nlohmann::json& doc);
[[nodiscard]] std::expected<StorageConfig, std::string> parse_storage(const nlohmann::json& doc);
[[nodiscard]] std::expected<FactsConfig, std::string> parse_facts(const nlohmann::json& doc);
[[nodiscard]] std::expected<BrainConfig, std::string> parse_brain(const nlohmann::json& doc);
[[nodiscard]] std::expected<QuietHoursConfig, std::string> parse_quiet_hours(const nlohmann::json& doc);
[[nodiscard]] std::expected<ProactiveConfig, std::string> parse_proactive(const nlohmann::json& doc);
[[nodiscard]] std::expected<PresenceConfig, std::string> parse_presence(const nlohmann::json& doc);
[[nodiscard]] std::expected<MediaConfig, std::string> parse_media(const nlohmann::json& doc);
[[nodiscard]] std::expected<ImageConfig, std::string> parse_image(const nlohmann::json& doc);
[[nodiscard]] std::expected<VoiceConfig, std::string> parse_voice(const nlohmann::json& doc);
[[nodiscard]] std::expected<WebConfig, std::string> parse_web(const nlohmann::json& doc);
[[nodiscard]] std::expected<McpConfig, std::string> parse_mcp(const nlohmann::json& doc);

/* The rule text of a section already decoded, or empty. validate_config() calls them in this order: telegram, llm,
   storage, logging, facts, quiet_hours, proactive, presence, media, image, voice, web, mcp. */
[[nodiscard]] std::string validate_telegram(const TelegramConfig& cfg);
[[nodiscard]] std::string validate_llm(const LlmConfig& cfg);
[[nodiscard]] std::string validate_logging(const LoggingConfig& cfg);
[[nodiscard]] std::string validate_storage(const StorageConfig& cfg);
[[nodiscard]] std::string validate_facts(const FactsConfig& cfg);
[[nodiscard]] std::string validate_quiet_hours(const QuietHoursConfig& cfg);
[[nodiscard]] std::string validate_proactive(const ProactiveConfig& cfg);
[[nodiscard]] std::string validate_presence(const PresenceConfig& cfg);
[[nodiscard]] std::string validate_media(const MediaConfig& cfg);
[[nodiscard]] std::string validate_image(const ImageConfig& cfg);
[[nodiscard]] std::string validate_voice(const VoiceConfig& cfg);
[[nodiscard]] std::string validate_web(const WebConfig& cfg);
[[nodiscard]] std::string validate_mcp(const McpConfig& cfg);

} // namespace aw::smlq_sfw::core::config_detail

#endif // CORE_SRC_CONFIG_SECTIONS_HPP
