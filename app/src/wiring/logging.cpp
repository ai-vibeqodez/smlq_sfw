/** @file logging.cpp The log level, the version line and the resolved-config record, moved out of runtime.cpp so the
    composition root stays the lifecycle and this file the start-up record. */

#include "wiring/logging.hpp"

#include "app/runtime.hpp"
#include "smlq_sfw/build_info.hpp"
#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <string>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {

int configure_logging(const core::Config& config) {
    /* validate_config() has already rejected an unrecognised level by name; a missing value here would mean the
       config bypassed validation, which is a programming error rather than an operator one. */
    const auto level = core::parse_log_level(config.logging.level);
    if (!level) {
        tel::Critical("app: logging.level '{}' is not a level; the config was not validated", config.logging.level);
        return kExitConfig;
    }
    telemetry::Logger::SetLevel(*level);
    /* Version and revision first: a shipped log is mapped to its source revision by this line. */
    tel::Info("app: starting smlq_sfw version={} revision={} log_level={}", build::kVersion, build::kGitRevision,
              core::log_level_name(*level));

    /* Resolved configuration at Debug for reproducibility. Secrets (api_hash, phone, proxy, tdlib_db_key) are never
       logged; the proxy, when set, is named as server:port (kind) by the channel that opens it. */
    const auto& tg = config.telegram;
    tel::Debug("config: telegram api_id={} husband_user_id={} tdlib_db_path='{}' auth_max_attempts={} "
               "connect_timeout_sec={} connect_attempts={} receive_failure_limit={} phone={}",
               tg.api_id, tg.husband_user_id, tg.tdlib_db_path, tg.auth_max_attempts, tg.connect_timeout_sec,
               tg.connect_attempts, tg.receive_failure_limit, tg.phone.empty() ? "unset" : "set");
    tel::Debug("config: rates contact={}/{} husband={}/{} message={}/{} outbound={}/{}", tg.contact_rate.burst,
               tg.contact_rate.refill_per_sec, tg.husband_rate.burst, tg.husband_rate.refill_per_sec,
               tg.message_rate.burst, tg.message_rate.refill_per_sec, tg.outbound_rate.burst,
               tg.outbound_rate.refill_per_sec);
    /* The two addresses are checked types: printing str() cannot print a password somebody put in a URL. */
    tel::Debug("config: logging.file='{}' max_size_mb={} max_files={} telemetry={} metrics_bind='{}'",
               config.logging.file, config.logging.max_size_mb, config.logging.max_files, config.telemetry_enabled,
               config.metrics_bind.str());
    tel::Debug("config: llm.providers={} embedding_providers={} system_prompt_bytes={} use_mock={} "
               "http_mock.endpoint='{}' rerank_endpoint='{}' rerank_model='{}'",
               config.llm.providers.size(), config.llm.embedding_providers.size(), config.llm.system_prompt.size(),
               config.llm.use_mock, config.http_mock.endpoint.str(), config.llm.rerank_endpoint,
               config.llm.rerank_model);
    /* Provider names, endpoints and models are not secrets; an api_key is never named here or anywhere in the log. */
    for (const auto& provider : config.llm.providers) {
        tel::Debug("config: llm.provider name='{}' endpoint='{}' model='{}'", provider.name, provider.endpoint,
                   provider.model);
    }
    for (const auto& provider : config.llm.embedding_providers) {
        tel::Debug("config: llm.embedding_provider name='{}' endpoint='{}' model='{}' dimension={}", provider.name,
                   provider.endpoint, provider.model,
                   provider.dimension ? fmt::format("{}", *provider.dimension) : std::string{"unset"});
    }
    /* The image generator's three: the server, the templates and where a finished picture is written. The endpoint
       is a checked type, so printing it cannot print a password. */
    tel::Debug("config: image.endpoint='{}' workflow_dir='{}' output_dir='{}'", config.image.endpoint.str(),
               config.image.workflow_dir, config.image.output_dir);
    if (config.llm.use_mock) {
        tel::Warn(
            "app: llm.use_mock=true — replies and embeddings come from the WireMock double at '{}', not from a model; "
            "the reranker stays off",
            config.http_mock.endpoint.str());
    }
    return kExitOk;
}

} // namespace aw::smlq_sfw::app::wiring
