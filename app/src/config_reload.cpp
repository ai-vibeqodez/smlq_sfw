/** @file config_reload.cpp ConfigPromptSource's swap and ConfigReloader's one watcher thread: the debounced re-read,
    the validated replacement, the keys it applies and the keys it names as restart-only */

#include "config_reload.hpp"

#include "app/config_loader.hpp"

#include "telemetry/logger.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app {

namespace {

/* The two keys this phase applies, and the only names in `changed_keys` whose change survives the reload. A key joins
   this list — and the reloadable table in docs/CONFIGURATION.md — only when its consumer has a safe apply path: the
   prompt is one string behind a mutex, and the log level is one atomic setter. */
constexpr std::string_view kPromptKey = "llm.system_prompt";
constexpr std::string_view kLogLevelKey = "logging.level";

/* The debounce and the poll window are one number on purpose: the thread polls with this timeout, so a change
   followed by a whole quiet window of it is the debounce, and an interrupted listen is answered within it too.
   250 ms is long enough for an editor's write-then-rename pair and short enough that the next reply uses the new
   persona. */
constexpr std::chrono::milliseconds kQuietWindow{250};

/* Every changed setting, by its dot path: the operator reads which keys need a restart, and no value — a secret's
   included — is ever part of the answer. One comparison per leaf of core::Config, because it has no reflection and a
   key the log omits would be a key the operator believes applied. */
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

    note("llm.endpoint", was.llm.endpoint, now.llm.endpoint);
    note("llm.model", was.llm.model, now.llm.model);
    note("llm.system_prompt", was.llm.system_prompt, now.llm.system_prompt);
    note("llm.embedding_endpoint", was.llm.embedding_endpoint, now.llm.embedding_endpoint);
    note("llm.embedding_model", was.llm.embedding_model, now.llm.embedding_model);
    note("llm.embedding_dimension", was.llm.embedding_dimension, now.llm.embedding_dimension);
    note("llm.rerank_endpoint", was.llm.rerank_endpoint, now.llm.rerank_endpoint);
    note("llm.rerank_model", was.llm.rerank_model, now.llm.rerank_model);
    note("llm.use_mock", was.llm.use_mock, now.llm.use_mock);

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
    note("telemetry_enabled", was.telemetry_enabled, now.telemetry_enabled);
    note("metrics_bind", was.metrics_bind, now.metrics_bind);
    return keys;
}

} // namespace

ConfigPromptSource::ConfigPromptSource(std::string prompt)
    : prompt_(std::move(prompt)) {}

std::string ConfigPromptSource::current() const {
    std::scoped_lock lock(mutex_);
    return prompt_;
}

void ConfigPromptSource::set(std::string prompt) {
    std::scoped_lock lock(mutex_);
    prompt_ = std::move(prompt);
}

ConfigReloader::ConfigReloader(std::filesystem::path path, std::shared_ptr<ConfigPromptSource> prompt,
                               std::shared_ptr<core::ITelemetry> telemetry, core::Config current)
    : path_(std::move(path)),
      prompt_(std::move(prompt)),
      telemetry_(std::move(telemetry)),
      current_(std::move(current)) {}

ConfigReloader::~ConfigReloader() {
    stop();
    /* The same discipline the run's own config copy follows: the owner wipes what it holds when it no longer needs
       it. Nothing here ever read a secret — the diff compares keys. */
    wipe_config_secrets(current_);
}

void ConfigReloader::start() {
    auto watch = platform::watch_file(path_);
    if (!watch) {
        /* A watcher that cannot be made is not a failed start: every setting is restart-only, which is what the log
           says and what the operator gets. */
        telemetry_->set_config_watch(false);
        tel::Error("app: config watch unavailable path='{}' ({}) — every setting is restart-only", path_.string(),
                   watch.error().message());
        return;
    }
    telemetry_->set_config_watch(true);
    watch_ = std::move(*watch);
    thread_ = std::thread([this] { run(); });
}

void ConfigReloader::stop() noexcept {
    stop_requested_.store(true, std::memory_order_release);
    if (thread_.joinable()) thread_.join();
}

void ConfigReloader::run() {
    /* start() only spawns the thread with a watch in hand; the check is here so the poll below reads one that exists. */
    if (!watch_) return;
    /* The moment of the newest change since the last reload. The reload waits until one whole quiet window followed
       it, so an editor's several records and its rename are one reload rather than three. */
    std::optional<std::chrono::steady_clock::time_point> pending;
    while (!stop_requested_.load(std::memory_order_acquire)) {
        for (const auto event : poll_events()) {
            if (event == platform::FileEvent::broken) {
                /* The directory itself went away. The reload is still due: the replacement may have landed while
                   the old watch was dying. No new watch means no more reloads, and the thread ends rather than
                   spinning on a broken one. */
                if (!rebuild_watch()) return;
            } else {
                /* A change of the file, not the watch losing it: the count is what the operator edited, and the
                   gauge keeps the instant the watch saw it. */
                telemetry_->config_watch_change();
            }
            pending = std::chrono::steady_clock::now();
        }
        if (pending && std::chrono::steady_clock::now() - *pending >= kQuietWindow) {
            pending.reset();
            reload();
        }
    }
}

std::vector<platform::FileEvent> ConfigReloader::poll_events() {
    /* A watch that is gone answers nothing; the loop returns on the rebuild failure that leaves it gone. */
    if (!watch_) return {};
    return watch_->poll(kQuietWindow);
}

bool ConfigReloader::rebuild_watch() {
    auto watch = platform::watch_file(path_);
    if (!watch) {
        watch_.reset();
        telemetry_->set_config_watch(false);
        tel::Error("app: config watch lost path='{}' ({}) — every setting is restart-only from here", path_.string(),
                   watch.error().message());
        return false;
    }
    watch_ = std::move(*watch);
    telemetry_->set_config_watch(true);
    return true;
}

core::ReloadResult ConfigReloader::reload() {
    auto candidate = core::load_config_file(path_);
    if (!candidate) {
        /* The candidate is dropped whole: the running configuration is the one the graph was built from. The
           message is the loader's, which names the setting and never its value. */
        const core::Error failure{core::ErrorCode::config_reload_failed, candidate.error().message};
        tel::Error("app: config reload failed code={}: {} — the running configuration stays", failure.code_name(),
                   failure.message);
        telemetry_->config_reload(core::ReloadResult::invalid);
        return core::ReloadResult::invalid;
    }

    auto next = std::move(*candidate);
    const auto changed = changed_keys(current_, next);
    /* The level to apply once the record that names it is written: a change to WARN must not drop its own line. */
    std::optional<core::LogLevel> level;
    bool applied = false;
    for (const auto& key : changed) {
        if (key == kPromptKey) {
            /* The swap every later generation reads. The text is never logged: the log names keys. */
            prompt_->set(next.llm.system_prompt);
        } else if (key == kLogLevelKey) {
            /* Validation accepted the name, so the one level table answers; nothing to apply if it somehow did not. */
            const auto parsed = core::parse_log_level(next.logging.level);
            if (!parsed) continue;
            level = parsed;
        } else {
            tel::Info("app: config reload: '{}' is restart-only — no safe apply path, the running value stays", key);
            continue;
        }
        applied = true;
        tel::Info("app: config reload applied '{}'", key);
    }
    /* The baseline follows the accepted file whether or not anything applied, so the next edit is diffed against what
       this one accepted. The copy it replaces is this object's own, so it is wiped rather than dropped. */
    wipe_config_secrets(current_);
    current_ = std::move(next);
    /* Last, so the lines above are written at the level the operator had until this reload. */
    if (level) tel::Logger::SetLevel(*level);
    auto result = core::ReloadResult::restart_only;
    if (applied) {
        result = core::ReloadResult::applied;
    } else if (changed.empty()) {
        result = core::ReloadResult::unchanged;
    }
    telemetry_->config_reload(result);
    return result;
}

} // namespace aw::smlq_sfw::app
