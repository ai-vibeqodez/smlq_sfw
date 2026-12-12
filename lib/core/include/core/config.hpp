/** @file config.hpp The config surface: one header per section under core/config/, gathered here so a caller needs
    one include. TelegramConfig (with ProxyConfig and RateLimit), LlmConfig, HttpMockConfig and ImageConfig,
    LoggingConfig, StorageConfig, the two address types (Endpoint, MetricsBind), Config itself and the parse/validate/
    load entry points. */

#ifndef CORE_CONFIG_HPP
#define CORE_CONFIG_HPP

#include "core/config/address.hpp"
#include "core/config/config.hpp"
#include "core/config/image.hpp"
#include "core/config/llm.hpp"
#include "core/config/logging.hpp"
#include "core/config/storage.hpp"
#include "core/config/telegram.hpp"

#endif // CORE_CONFIG_HPP
