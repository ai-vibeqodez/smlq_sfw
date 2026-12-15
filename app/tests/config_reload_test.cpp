/** @file config_reload_test.cpp ConfigReloader over a real file and the platform watch: a validated replacement is what
    the prompt source answers, an invalid one changes nothing, the watcher sees an atomic replace, and no secret value
    reaches the reload log */

#include "config_reload.hpp"

#include "app/config_loader.hpp"
#include "core/config.hpp"
#include "telemetry/logger.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace app = aw::smlq_sfw::app;
namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;
namespace fs = std::filesystem;

namespace {

/* The config the run started from and the log a reload writes, in one directory of the case's own. */
struct Scratch {
    fs::path dir = fs::temp_directory_path() / "smlq_config_reload_test";
    fs::path config = dir / "config.json";
    fs::path log = dir / "smlq_sfw.log";

    Scratch() {
        std::error_code error;
        fs::remove_all(dir, error);
        fs::create_directories(dir, error);
    }
    ~Scratch() {
        std::error_code error;
        fs::remove_all(dir, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    /* Whole text under a temporary name, then a rename over the config: the atomic replace an editor makes, and the
       shape the directory watch is for. */
    void write(std::string_view text) const {
        const auto temp = dir / "config.json.tmp";
        std::ofstream(temp) << text;
        fs::rename(temp, config);
    }
};

/* A document validation accepts: the prompt, the credentials it requires, the level (the default one unless a case
   changes it) and an optional phone — the secret a restart-only case changes. */
nlohmann::json config_with(std::string prompt, std::string phone = {}, std::string level = "INFO") {
    return {{"telemetry_enabled", false},
            {"logging", {{"level", std::move(level)}}},
            {"llm", {{"system_prompt", std::move(prompt)}}},
            {"telegram",
             {{"api_id", 1},
              {"api_hash", "abcdef0123456789abcdef0123456789"},
              {"husband_user_id", 1},
              {"phone", std::move(phone)}}}};
}

/* What the reloader reported: the last outcome and how many attempts it counted. The reload thread writes it and the
   test reads it, so it is atomic. */
struct RecordingTelemetry final : core::ITelemetry {
    std::atomic<int> attempts{0};
    std::atomic<core::ReloadResult> last{core::ReloadResult::unchanged};
    /* What the watch reported: whether one runs, and how many changes it saw since the thread started. */
    std::atomic<bool> watching{false};
    std::atomic<int> changes{0};

    void config_reload(core::ReloadResult result) override {
        last.store(result);
        attempts.fetch_add(1);
    }
    void set_config_watch(bool is_watching) override { watching.store(is_watching); }
    void config_watch_change() override { changes.fetch_add(1); }
};

/* The logger is one process-wide object: this case points it at its own file, flushes it through Shutdown() before
   the file is read, and gives a working logger back to whatever runs next. Declared before the reloader, so the
   watcher is joined before the sink goes away. */
class CaseLog {
public:
    explicit CaseLog(const fs::path& file)
        : file_(file) {
        tel::Logger::Init("config-reload-test");
        tel::Logger::OpenFile(file, 16, 3);
    }
    ~CaseLog() {
        tel::Logger::Shutdown();
        tel::Logger::Init("config-reload-test");
    }
    CaseLog(const CaseLog&) = delete;
    CaseLog& operator=(const CaseLog&) = delete;

    [[nodiscard]] std::string contents() {
        /* Shutdown() flushes every sink before it drops them, and the logger is re-initialised so a later record is
           still console-logged rather than lost. */
        tel::Logger::Shutdown();
        tel::Logger::Init("config-reload-test");
        std::ifstream in(file_);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

private:
    fs::path file_;
};

} // namespace

TEST_CASE("config_reload: a validated replacement is what the prompt source answers", "[app][reload]") {
    Scratch scratch;
    scratch.write(config_with("old persona").dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>("old persona");
    auto current = core::load_config_file(scratch.config);
    REQUIRE(current.has_value());
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);

    scratch.write(config_with("new persona").dump());
    REQUIRE(reloader.reload() == core::ReloadResult::applied);

    /* The next generation reads exactly this: the swap, not a second copy nothing updates. */
    CHECK(prompt->current() == "new persona");
    CHECK(telemetry->attempts.load() == 1);
    CHECK(telemetry->last.load() == core::ReloadResult::applied);
    const auto text = logs.contents();
    CHECK(text.contains("app: config reload applied 'llm.system_prompt'"));
    /* The log names the key; the persona itself never reaches it. */
    CHECK_FALSE(text.contains("new persona"));
}

TEST_CASE("config_reload: an invalid replacement changes nothing and logs the rule that broke", "[app][reload]") {
    Scratch scratch;
    scratch.write(config_with("old persona").dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>("old persona");
    auto current = core::load_config_file(scratch.config);
    REQUIRE(current.has_value());
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);

    /* The validator's own rule for the key: an empty persona is refused before anything is swapped. */
    scratch.write(config_with("").dump());
    REQUIRE(reloader.reload() == core::ReloadResult::invalid);

    CHECK(prompt->current() == "old persona");
    CHECK(telemetry->last.load() == core::ReloadResult::invalid);
    const auto text = logs.contents();
    CHECK(text.contains("config_reload_failed"));
    CHECK(text.contains("llm.system_prompt must be non-empty"));
}

/* A valid replacement whose only change is a setting with no safe apply path: the value stays what the graph was
   built with, and the line names the key. A secret is a key like any other — it is never written down. */
TEST_CASE("config_reload: a restart-only change names its key and never its value", "[app][reload]") {
    Scratch scratch;
    scratch.write(config_with("old persona").dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>("old persona");
    auto current = core::load_config_file(scratch.config);
    REQUIRE(current.has_value());
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);

    scratch.write(config_with("old persona", "+79990001122").dump());
    REQUIRE(reloader.reload() == core::ReloadResult::restart_only);

    CHECK(prompt->current() == "old persona");
    CHECK(telemetry->last.load() == core::ReloadResult::restart_only);
    const auto text = logs.contents();
    CHECK(text.contains("'telegram.phone' is restart-only"));
    CHECK_FALSE(text.contains("+79990001122"));
}

/* A provider's budget is part of the ordered entry, so changing it is a change of `llm.providers`: restart-only,
   one Info naming the array and never the cap or cost value. */
TEST_CASE("config_reload: a provider cap change is restart-only with its array", "[app][reload]") {
    Scratch scratch;
    auto document = config_with("old persona");
    const nlohmann::json provider = {{"name", "local-gemma"},
                                     {"endpoint", "http://127.0.0.1:6969"},
                                     {"model", "gemma-test"},
                                     {"daily_token_cap", 10},
                                     {"input_cost_micros_per_mtok", 1000}};
    document.at("llm") =
        nlohmann::json{{"system_prompt", "old persona"}, {"providers", nlohmann::json::array({provider})}};
    scratch.write(document.dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>("old persona");
    auto current = core::load_config_file(scratch.config);
    REQUIRE(current.has_value());
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);

    document.at("llm").at("providers").at(0).at("daily_token_cap") = 20;
    document.at("llm").at("providers").at(0).at("input_cost_micros_per_mtok") = 2000;
    scratch.write(document.dump());
    REQUIRE(reloader.reload() == core::ReloadResult::restart_only);

    CHECK(prompt->current() == "old persona");
    CHECK(telemetry->last.load() == core::ReloadResult::restart_only);
    const auto text = logs.contents();
    CHECK(text.contains("'llm.providers' is restart-only"));
    CHECK_FALSE(text.contains("'daily_token_cap'"));
    CHECK_FALSE(text.contains("'input_cost_micros_per_mtok'"));
}

/* The second reloadable key: the level reaches the running logger through its one setter, so what is below it is
   dropped from both sinks and what is at or above it is written — the line that names the change included, because it
   precedes the change. */
TEST_CASE("config_reload: a validated log level is applied to the running logger", "[app][reload]") {
    Scratch scratch;
    scratch.write(config_with("old persona").dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>("old persona");
    auto current = core::load_config_file(scratch.config);
    REQUIRE(current.has_value());
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);

    scratch.write(config_with("old persona", "", "ERROR").dump());
    REQUIRE(reloader.reload() == core::ReloadResult::applied);

    CHECK_FALSE(tel::Logger::ShouldLog(tel::LogLevel::Info));
    CHECK(tel::Logger::ShouldLog(tel::LogLevel::Error));
    tel::Info("dropped at the new level");
    tel::Error("written at the new level");
    /* A second edit lifts it again: a level is not a one-way trip, and validation is what decides the set of values. */
    scratch.write(config_with("old persona", "", "TRACE").dump());
    REQUIRE(reloader.reload() == core::ReloadResult::applied);
    CHECK(tel::Logger::ShouldLog(tel::LogLevel::Trace));
    tel::Debug("written after the level rose");
    const auto text = logs.contents();
    CHECK(text.contains("app: config reload applied 'logging.level'"));
    CHECK_FALSE(text.contains("dropped at the new level"));
    CHECK(text.contains("written at the new level"));
    CHECK(text.contains("written after the level rose"));
    CHECK(prompt->current() == "old persona");
}

/* The thread, through the real watch: the replacement is written under another name and renamed over the config, so
   the case pins both the debounce's bound and the atomic replace an editor makes. */
TEST_CASE("config_reload: the watcher applies an atomic replace within its bound", "[app][reload]") {
    Scratch scratch;
    scratch.write(config_with("old persona").dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>("old persona");
    auto current = core::load_config_file(scratch.config);
    REQUIRE(current.has_value());
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);
    reloader.start();

    scratch.write(config_with("new persona").dump());
    /* One 250 ms quiet window plus one 250 ms poll, with slack for a loaded machine: the plan's bound, not a race. */
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (prompt->current() != "new persona" && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    reloader.stop();

    REQUIRE(prompt->current() == "new persona");
    CHECK(telemetry->last.load() == core::ReloadResult::applied);
    /* The watch is the reason the reload happened: one was running, and it reported the edit. */
    CHECK(telemetry->watching.load());
    CHECK(telemetry->changes.load() >= 1);
}
