/** @file config_reload.cpp ConfigPromptSource's swap and ConfigReloader's one watcher thread: the debounced re-read,
    the validated replacement, the keys it applies and the keys it names as restart-only */

#include "config_reload.hpp"

#include "app/config_loader.hpp"
#include "config_diff.hpp"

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
