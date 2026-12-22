/** @file config_reload_test.cpp ConfigReloader over a real file and the platform watch: a validated replacement is what
    the prompt source answers, an invalid one changes nothing, the watcher sees an atomic replace, an edit of every
    section is named as restart-only, and no secret value reaches the reload log */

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
#include <ranges>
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

/* `document` with `key` set to `value`, the key created when it is missing: the bounds-safe merge, because an unchecked
   operator[] is refused in a test as anywhere else. */
void set_key(nlohmann::json& document, std::string_view key, nlohmann::json value) {
    document.update(nlohmann::json{{key, std::move(value)}});
}

/* What one reload between two files answered and wrote. */
struct ReloadOutcome {
    core::ReloadResult result;
    /* What the reloader counted for the attempt. */
    core::ReloadResult counted;
    /* The whole log of the run, read once the attempt is over. */
    std::string text;
};

/* A run started from the file `before` describes and handed the file `after` describes as the replacement: the same
   reloader, log and telemetry the cases above build, in one place. The start document must validate — its refusal is
   the case's own mistake, so the validator's message is the failure. */
ReloadOutcome reload_between(const nlohmann::json& before, const nlohmann::json& after) {
    Scratch scratch;
    scratch.write(before.dump());
    CaseLog logs(scratch.log);
    auto telemetry = std::make_shared<RecordingTelemetry>();
    auto prompt = std::make_shared<app::ConfigPromptSource>(before.at("llm").at("system_prompt").get<std::string>());
    auto current = core::load_config_file(scratch.config);
    if (!current) FAIL("the start document must validate: " << current.error().message);
    app::ConfigReloader reloader(scratch.config, prompt, telemetry, *current);

    scratch.write(after.dump());
    const auto result = reloader.reload();
    return {result, telemetry->last.load(), logs.contents()};
}

/* The records' messages: each line of the log without the four bracketed fields the file pattern writes ahead of its
   message — timestamp, thread id, level and source (kFilePattern in telemetry/logger.cpp) — because those spell any
   short number. Nothing else of a record is dropped, so a value inside brackets in the message is still seen; a line
   that does not open with all four fields continues the message above it and is kept whole. */
[[nodiscard]] std::string messages(std::string_view text) {
    const auto without_prefix = [](std::string_view line) -> std::string_view {
        std::string_view rest = line;
        for (int field = 0; field < 4; ++field) {
            const auto close = rest.find("] ");
            if (!rest.starts_with('[') || close == std::string_view::npos) return line;
            rest.remove_prefix(close + 2);
        }
        return rest;
    };
    std::string left;
    for (const auto line : std::views::split(text, '\n')) {
        left.append(without_prefix(std::string_view(line.begin(), line.end())));
        left += '\n';
    }
    return left;
}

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
    const nlohmann::json provider = {{"name", "local-chat"},
                                     {"endpoint", "http://127.0.0.1:6969"},
                                     {"model", "chat-test"},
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

/* The sections the diff was written before — MCP, Web, Voice and Presence — and the leaves added to older sections
   since. An edit of each is restart-only, and the line names the key; a boolean has no value to look for, so the key
   is what the case asserts. */
TEST_CASE("config_reload: an mcp.enabled edit is restart-only and names the key", "[app][reload]") {
    nlohmann::json before = config_with("old persona");
    set_key(before, "mcp", {{"enabled", true}, {"servers", nlohmann::json::array()}});
    nlohmann::json after = before;
    after.at("mcp").at("enabled") = false;

    const auto outcome = reload_between(before, after);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'mcp.enabled' is restart-only"));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
}

/* A feed whose address carries a credential is dropped: one restart-only key, and the address is in no line — the
   diff compares the list and logs its name. */
TEST_CASE("config_reload: a dropped feed is restart-only as web.feeds and its address reaches no line",
          "[app][reload]") {
    nlohmann::json before = config_with("old persona");
    set_key(before, "web", {{"feeds", nlohmann::json::array({"https://example.test/f.xml?token=FEED-TOKEN-4b1c"})}});
    nlohmann::json after = before;
    after.at("web").at("feeds") = nlohmann::json::array();

    const auto outcome = reload_between(before, after);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'web.feeds' is restart-only"));
    CHECK_FALSE(outcome.text.contains("FEED-TOKEN-4b1c"));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
}

TEST_CASE("config_reload: a voice.enabled edit is restart-only and names the key", "[app][reload]") {
    nlohmann::json before = config_with("old persona");
    set_key(before, "voice", {{"enabled", true}});
    nlohmann::json after = before;
    after.at("voice").at("enabled") = false;

    const auto outcome = reload_between(before, after);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'voice.enabled' is restart-only"));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
}

TEST_CASE("config_reload: a presence.defer_replies edit is restart-only and names the key", "[app][reload]") {
    nlohmann::json before = config_with("old persona");
    set_key(before, "presence", {{"defer_replies", false}});
    nlohmann::json after = before;
    after.at("presence").at("defer_replies") = true;

    const auto outcome = reload_between(before, after);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'presence.defer_replies' is restart-only"));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
}

/* The bound is 1..16 (CONFIGURATION § Keys), so the new value is a number any timestamp also spells: two runs that
   differ only in it must log the same messages, and a record that carried the value would set them apart. */
TEST_CASE("config_reload: an llm.tools.max_rounds edit is restart-only and the number reaches no record",
          "[app][reload]") {
    nlohmann::json before = config_with("old persona");
    set_key(before.at("llm"), "tools", {{"max_rounds", 4}});
    nlohmann::json nine = before;
    nine.at("llm").at("tools").at("max_rounds") = 9;
    nlohmann::json twelve = before;
    twelve.at("llm").at("tools").at("max_rounds") = 12;

    const auto outcome = reload_between(before, nine);
    const auto other = reload_between(before, twelve);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'llm.tools.max_rounds' is restart-only"));
    CHECK(messages(outcome.text) == messages(other.text));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
}

/* The bound is 1..600, so the same two runs: the number is in no message either of them wrote. */
TEST_CASE("config_reload: an image.submit_timeout_sec edit is restart-only and the number reaches no record",
          "[app][reload]") {
    nlohmann::json before = config_with("old persona");
    set_key(before, "image", {{"submit_timeout_sec", 30}});
    nlohmann::json raised = before;
    raised.at("image").at("submit_timeout_sec") = 234;
    nlohmann::json highest = before;
    highest.at("image").at("submit_timeout_sec") = 600;

    const auto outcome = reload_between(before, raised);
    const auto other = reload_between(before, highest);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'image.submit_timeout_sec' is restart-only"));
    CHECK(messages(outcome.text) == messages(other.text));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
}

/* An MCP server's headers hold secrets, so the servers compare as one key — `llm.providers`' shape — and never by
   entry or by field: a changed header value is a change of `mcp.servers`, and neither secret is in a line. */
TEST_CASE("config_reload: a changed MCP server header is restart-only with its array and no secret reaches a line",
          "[app][reload]") {
    const nlohmann::json server = {{"name", "srv"},
                                   {"transport", "http"},
                                   {"endpoint", "http://127.0.0.1:9/mcp"},
                                   {"headers", {{"Authorization", "Bearer MCP-HEADER-SECRET-9f2e"}}}};
    nlohmann::json before = config_with("old persona");
    set_key(before, "mcp", {{"enabled", true}, {"servers", nlohmann::json::array({server})}});
    nlohmann::json after = before;
    after.at("mcp").at("servers").at(0).at("headers").at("Authorization") = "Bearer MCP-HEADER-SECRET-7c3d";

    const auto outcome = reload_between(before, after);

    INFO(outcome.text);
    REQUIRE(outcome.result == core::ReloadResult::restart_only);
    CHECK(outcome.text.contains("'mcp.servers' is restart-only"));
    CHECK_FALSE(outcome.text.contains("MCP-HEADER-SECRET-9f2e"));
    CHECK_FALSE(outcome.text.contains("MCP-HEADER-SECRET-7c3d"));
    CHECK(outcome.counted == core::ReloadResult::restart_only);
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
