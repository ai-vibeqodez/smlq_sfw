/** @file config_diff.cpp changed_keys — the one comparison per leaf of core::Config that names the settings two
    validated configurations differ in, an array as one key */

#include "config_diff.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::app {

/* Every changed setting, by its dot path, in the order core::Config declares its sections: the operator reads which
   keys need a restart, and no value — a secret's included — is ever part of the answer. One comparison per leaf of
   core::Config, because it has no reflection and a key the log omits would be a key the operator believes applied. The
   list is kept by hand, so a new leaf joins it in the commit that adds it: config_diff_test.cpp pins the count, which
   catches a drop but never an addition. */
std::vector<std::string> changed_keys(const core::Config& was, const core::Config& now) {
    std::vector<std::string> keys;
    const auto note = [&keys](std::string_view key, const auto& was_value, const auto& now_value) {
        if (!(was_value == now_value)) keys.emplace_back(key);
    };

    const auto& telegram = was.telegram;
    const auto& new_telegram = now.telegram;
    note("telegram.api_id", telegram.api_id, new_telegram.api_id);
    note("telegram.api_hash", telegram.api_hash, new_telegram.api_hash);
    note("telegram.phone", telegram.phone, new_telegram.phone);
    note("telegram.tdlib_db_path", telegram.tdlib_db_path, new_telegram.tdlib_db_path);
    note("telegram.husband_user_id", telegram.husband_user_id, new_telegram.husband_user_id);
    note("telegram.auth_max_attempts", telegram.auth_max_attempts, new_telegram.auth_max_attempts);
    note("telegram.connect_timeout_sec", telegram.connect_timeout_sec, new_telegram.connect_timeout_sec);
    note("telegram.connect_attempts", telegram.connect_attempts, new_telegram.connect_attempts);
    note("telegram.receive_failure_limit", telegram.receive_failure_limit, new_telegram.receive_failure_limit);
    note("telegram.proxy", telegram.proxy, new_telegram.proxy);
    note("telegram.tdlib_db_key", telegram.tdlib_db_key, new_telegram.tdlib_db_key);
    note("telegram.answer_groups", telegram.answer_groups, new_telegram.answer_groups);
    const auto rate = [&note](std::string_view prefix, const core::RateLimit& before, const core::RateLimit& after) {
        note(std::string{prefix} + ".burst", before.burst, after.burst);
        note(std::string{prefix} + ".refill_per_sec", before.refill_per_sec, after.refill_per_sec);
    };
    rate("telegram.contact_rate", telegram.contact_rate, new_telegram.contact_rate);
    rate("telegram.husband_rate", telegram.husband_rate, new_telegram.husband_rate);
    rate("telegram.message_rate", telegram.message_rate, new_telegram.message_rate);
    rate("telegram.outbound_rate", telegram.outbound_rate, new_telegram.outbound_rate);

    note("llm.providers", was.llm.providers, now.llm.providers);
    note("llm.embedding_providers", was.llm.embedding_providers, now.llm.embedding_providers);
    note("llm.system_prompt", was.llm.system_prompt, now.llm.system_prompt);
    note("llm.rerank_endpoint", was.llm.rerank_endpoint, now.llm.rerank_endpoint);
    note("llm.rerank_model", was.llm.rerank_model, now.llm.rerank_model);
    note("llm.use_mock", was.llm.use_mock, now.llm.use_mock);
    note("llm.min_timeout_sec", was.llm.min_timeout_sec, now.llm.min_timeout_sec);
    note("llm.tools.max_rounds", was.llm.tools.max_rounds, now.llm.tools.max_rounds);

    note("http_mock.endpoint", was.http_mock.endpoint, now.http_mock.endpoint);
    note("logging.level", was.logging.level, now.logging.level);
    note("logging.file", was.logging.file, now.logging.file);
    note("logging.max_size_mb", was.logging.max_size_mb, now.logging.max_size_mb);
    note("logging.max_files", was.logging.max_files, now.logging.max_files);
    note("storage.path", was.storage.path, now.storage.path);
    note("storage.retention_days", was.storage.retention_days, now.storage.retention_days);
    note("storage.trace_retention_days", was.storage.trace_retention_days, now.storage.trace_retention_days);
    note("facts.enabled", was.facts.enabled, now.facts.enabled);
    note("facts.extract_contacts", was.facts.extract_contacts, now.facts.extract_contacts);
    note("facts.min_confidence", was.facts.min_confidence, now.facts.min_confidence);
    note("brain.typos_enabled", was.brain.typos_enabled, now.brain.typos_enabled);
    note("brain.live_reply", was.brain.live_reply, now.brain.live_reply);
    note("quiet_hours.start", was.quiet_hours.start_minute, now.quiet_hours.start_minute);
    note("quiet_hours.end", was.quiet_hours.end_minute, now.quiet_hours.end_minute);
    note("proactive.enabled", was.proactive.enabled, now.proactive.enabled);
    note("proactive.cooldown_hours", was.proactive.cooldown_hours, now.proactive.cooldown_hours);
    note("proactive.daily_budget", was.proactive.daily_budget, now.proactive.daily_budget);
    note("proactive.ignore_quiet_hours", was.proactive.ignore_quiet_hours, now.proactive.ignore_quiet_hours);
    note("presence.chatting_window_min", was.presence.chatting_window_min, now.presence.chatting_window_min);
    note("presence.defer_replies", was.presence.defer_replies, now.presence.defer_replies);
    note("presence.deferred_max_age_hours", was.presence.deferred_max_age_hours, now.presence.deferred_max_age_hours);
    note("media.transcription.endpoint", was.media.transcription.endpoint, now.media.transcription.endpoint);
    note("media.transcription.model", was.media.transcription.model, now.media.transcription.model);
    note("media.max_file_bytes", was.media.max_file_bytes, now.media.max_file_bytes);
    note("media.voice_max_seconds", was.media.voice_max_seconds, now.media.voice_max_seconds);
    note("media.vision_enabled", was.media.vision_enabled, now.media.vision_enabled);
    note("media.analyse_contacts", was.media.analyse_contacts, now.media.analyse_contacts);
    note("media.max_image_bytes", was.media.max_image_bytes, now.media.max_image_bytes);
    note("media.description_max_chars", was.media.description_max_chars, now.media.description_max_chars);
    note("media.vision_model", was.media.vision_model, now.media.vision_model);
    note("image.endpoint", was.image.endpoint, now.image.endpoint);
    note("image.workflow_dir", was.image.workflow_dir, now.image.workflow_dir);
    note("image.output_dir", was.image.output_dir, now.image.output_dir);
    note("image.submit_timeout_sec", was.image.submit_timeout_sec, now.image.submit_timeout_sec);
    note("voice.enabled", was.voice.enabled, now.voice.enabled);
    note("voice.engine", was.voice.engine, now.voice.engine);
    note("voice.endpoint", was.voice.endpoint, now.voice.endpoint);
    note("voice.max_chars", was.voice.max_chars, now.voice.max_chars);
    note("voice.cache_dir", was.voice.cache_dir, now.voice.cache_dir);
    note("voice.cache_max_entries", was.voice.cache_max_entries, now.voice.cache_max_entries);
    note("voice.cache_max_bytes", was.voice.cache_max_bytes, now.voice.cache_max_bytes);
    note("web.enabled", was.web.enabled, now.web.enabled);
    note("web.feeds", was.web.feeds, now.web.feeds);
    note("web.fetch_timeout_sec", was.web.fetch_timeout_sec, now.web.fetch_timeout_sec);
    note("web.max_body_bytes", was.web.max_body_bytes, now.web.max_body_bytes);
    note("web.dedup_minutes", was.web.dedup_minutes, now.web.dedup_minutes);
    note("mcp.enabled", was.mcp.enabled, now.mcp.enabled);
    note("mcp.servers", was.mcp.servers, now.mcp.servers);
    note("telemetry_enabled", was.telemetry_enabled, now.telemetry_enabled);
    note("metrics_bind", was.metrics_bind, now.metrics_bind);
    return keys;
}

} // namespace aw::smlq_sfw::app
