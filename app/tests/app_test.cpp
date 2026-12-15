/** @file app_test.cpp drives run(), run_configured() and run_with_signals() through the seams */

#include "app/app.hpp"
#include "app/runtime.hpp"

#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "telemetry/logger.hpp"

#include "test_env.hpp"

#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <stdexcept>
#include <thread>
#include <vector>

#include <aw/tobus/tobus.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <csignal>

/*
 * app::run loops until a signal or a fatal condition; the tests below drive the fatal paths, which end by themselves.
 * Each run works in a scratch directory because run() opens the configured log file, smlq_sfw.log in the cwd by
 * default.
 */

namespace {

namespace fs = std::filesystem;

struct ScratchCwd {
    fs::path old = fs::current_path();
    fs::path dir = fs::temp_directory_path() / "smlq_app_run_test";
    ScratchCwd() {
        fs::remove_all(dir);
        fs::create_directories(dir);
        fs::current_path(dir);
    }
    ~ScratchCwd() {
        /* run() shuts the logger down; later tests in this process still log. */
        fs::current_path(old);
        aw::smlq_sfw::telemetry::Logger::Init("test");
        fs::remove_all(dir);
    }
    ScratchCwd(const ScratchCwd&) = delete;
    ScratchCwd& operator=(const ScratchCwd&) = delete;
};

int run_app(const std::string& config_path) {
    std::vector<std::string> storage{"smlq_sfw", "--config", config_path};
    std::vector<char*> argv{storage.at(0).data(), storage.at(1).data(), storage.at(2).data()};
    return aw::smlq_sfw::app::run(std::span<char*>{argv});
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::size_t count(const std::string& text, std::string_view needle) {
    std::size_t n = 0;
    for (auto pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + needle.size())) {
        ++n;
    }
    return n;
}

/* A valid config whose tdlib_db_path lies below a regular file named `blocker` in `dir`, so it can never become a
   directory and the channel's start() fails: exit 3, not the config exit 1. Built with nlohmann, not by string
   concatenation: a Windows temp path contains backslashes, which an unescaped JSON literal turns into invalid
   escapes and the loader then rejects with exit 1. */
nlohmann::json unwritable_tdlib_config(const fs::path& dir) {
    return {
        {"telemetry_enabled", false},
        {"storage", {{"path", (dir / "db" / "state.sqlite3").string()}}},
        {"telegram",
         {{"tdlib_db_path", (dir / "blocker" / "db").string()},
          {"api_id", 1},
          {"api_hash", "abcdef0123456789abcdef0123456789"},
          {"husband_user_id", 1}}},
    };
}

struct ManualStop final : aw::smlq_sfw::app::StopSource {
    std::atomic<bool> requested{false};
    std::atomic<bool> brain_stop_observed{false};
    [[nodiscard]] bool stop_requested() const noexcept override { return requested.load(); }
    void request_stop() noexcept override { requested.store(true); }
    void brain_stopped() noexcept override { brain_stop_observed.store(true); }
};

/* Lifecycle-only like the real IChannel: it receives outbound traffic as bus commands, subscribed in start() and
   cancelled in stop(), which is also how the production graph reaches a channel. */
struct FakeChannel final : aw::smlq_sfw::core::channel::IChannel {
    FakeChannel(std::shared_ptr<aw::tobus::IEventBus> event_bus, std::atomic<bool>& started_value,
                std::atomic<bool>& stopped_value, std::atomic<int>& sends_value, std::atomic<int>& typings_value,
                std::mutex& mutex_value, std::vector<std::string>& order_value, bool throw_value = false)
        : bus(std::move(event_bus)),
          started(started_value),
          stopped(stopped_value),
          sends(sends_value),
          typings(typings_value),
          mutex(mutex_value),
          order(order_value),
          throw_on_start(throw_value) {}

    FakeChannel(std::shared_ptr<aw::tobus::IEventBus> event_bus, ManualStop& stop_value,
                std::atomic<bool>& started_value, std::atomic<bool>& stopped_value, std::atomic<int>& sends_value,
                std::atomic<int>& typings_value, std::mutex& mutex_value, std::vector<std::string>& order_value,
                bool throw_value = false)
        : bus(std::move(event_bus)),
          stop_source(&stop_value),
          started(started_value),
          stopped(stopped_value),
          sends(sends_value),
          typings(typings_value),
          mutex(mutex_value),
          order(order_value),
          throw_on_start(throw_value) {}

    std::shared_ptr<aw::tobus::IEventBus> bus;
    ManualStop* stop_source = nullptr;
    std::atomic<bool>& started;
    std::atomic<bool>& stopped;
    std::atomic<int>& sends;
    std::atomic<int>& typings;
    std::mutex& mutex;
    std::vector<std::string>& order;
    bool throw_on_start = false;
    std::vector<aw::tobus::Subscription> subscriptions;

    aw::tpl::threading::tasks::Task<void> start() override {
        if (throw_on_start) throw std::runtime_error("fake start");
        subscriptions.push_back(bus->subscribe<aw::smlq_sfw::core::channel::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](aw::smlq_sfw::core::channel::SendMessageCommand) -> aw::tpl::threading::tasks::Task<void> {
                sends.fetch_add(1);
                co_return;
            }));
        subscriptions.push_back(bus->subscribe<aw::smlq_sfw::core::channel::SendTypingCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](aw::smlq_sfw::core::channel::SendTypingCommand) -> aw::tpl::threading::tasks::Task<void> {
                typings.fetch_add(1);
                co_return;
            }));
        started.store(true);
        co_return;
    }
    aw::tpl::threading::tasks::Task<void> stop() override {
        {
            std::scoped_lock lock(mutex);
            order.emplace_back(stop_source != nullptr && !stop_source->brain_stop_observed.load() ? "invalid"
                                                                                                  : "channel stopped");
        }
        subscriptions.clear();
        stopped.store(true);
        co_return;
    }
    /* The first step of the shutdown order: recorded before Brain's stop() can have been observed. */
    void stop_accepting() override {
        std::scoped_lock lock(mutex);
        order.emplace_back(stop_source != nullptr && stop_source->brain_stop_observed.load() ? "invalid"
                                                                                             : "accepting stopped");
    }
};

/* What run_configured owns while the fake itself stays the test's: the fake's stop() runs on a pool thread and
   reads its members, so its deletion is the test's, on the test thread, after worker.join() and the stopped.load()
   every case ends with — an acquire that pairs with stop()'s own stopped.store(true), the pool thread's last touch
   of the object. Deleted on the worker inside run_configured instead, that free is the one ordering TSan could not
   see (a race report in one of six full tsan runs). */
struct ChannelOwner final : aw::smlq_sfw::core::channel::IChannel {
    std::shared_ptr<FakeChannel> fake;
    explicit ChannelOwner(std::shared_ptr<FakeChannel> owned)
        : fake(std::move(owned)) {}
    aw::tpl::threading::tasks::Task<void> start() override { return fake->start(); }
    aw::tpl::threading::tasks::Task<void> stop() override { return fake->stop(); }
    void stop_accepting() override { fake->stop_accepting(); }
};

} // namespace

TEST_CASE("app: unwritable tdlib dir fails start-up with a non-zero code and a Critical record",
          "[app][run][E2E-CLI-07]") {
    ScratchCwd cwd;
    /* A path below a regular file can never become a directory. Valid credentials keep exit 3 (not the config exit 1). */
    std::ofstream(cwd.dir / "blocker") << "x";
    std::ofstream(cwd.dir / "config.json") << unwritable_tdlib_config(cwd.dir).dump();

    REQUIRE(run_app((cwd.dir / "config.json").string()) == 3);

    const auto log = slurp(cwd.dir / "smlq_sfw.log");
    REQUIRE(log.contains("[critical]"));
    REQUIRE(log.contains("channel start failed"));
}

/* The container's read-only rootfs (compose.prod.yml) makes smlq_sfw.log unopenable. That is a Warn on the console
   sink, not the failure: start-up goes on to the real outcome, here the channel's exit 3. */
TEST_CASE("app: an unopenable log file is a Warn on the console, never the failure", "[app][run]") {
    ScratchCwd cwd;
    fs::create_directory(cwd.dir / "smlq_sfw.log");
    std::ofstream(cwd.dir / "blocker") << "x";
    std::ofstream(cwd.dir / "config.json") << unwritable_tdlib_config(cwd.dir).dump();

    smlq_test::CaptureStdout capture;
    REQUIRE(run_app((cwd.dir / "config.json").string()) == 3);
    const auto console = capture.str();
    CHECK(console.contains("no file sink"));
    CHECK(console.contains("channel start failed"));
}

/* logging.file in the config is where the run is written: the parent directory is made, nothing lands in the
   cwd, and a restart appends — the previous run's last records are what explains it. */
TEST_CASE("app: logging.file names the file the run is logged to, and the next run appends to it", "[app][run]") {
    ScratchCwd cwd;
    std::ofstream(cwd.dir / "blocker") << "x";
    auto config = unwritable_tdlib_config(cwd.dir);
    config.emplace("logging", nlohmann::json{{"file", (cwd.dir / "logs" / "service.log").string()}});
    std::ofstream(cwd.dir / "config.json") << config.dump();

    REQUIRE(run_app((cwd.dir / "config.json").string()) == 3);
    REQUIRE(run_app((cwd.dir / "config.json").string()) == 3);
    REQUIRE_FALSE(fs::exists(cwd.dir / "smlq_sfw.log"));

    const auto log = slurp(cwd.dir / "logs" / "service.log");
    REQUIRE(log.contains("[critical]"));
    /* Both runs are in the one file: each logged its start and its failure once. */
    REQUIRE(count(log, "app: starting smlq_sfw") == 2);
    REQUIRE(count(log, "channel start failed") == 2);
}

TEST_CASE("app: an exception escaping start-up is caught, logged and mapped to a non-zero code", "[app][run]") {
    ScratchCwd cwd;
    /* The factory stands in for any collaborator that throws while the graph is built. */
    smlq_test::ScratchDatabase db{"app"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    aw::smlq_sfw::telemetry::Logger::Init("exception-test");
    /* run_with_signals() does no logger setup: a host that calls it directly attaches the file sink itself. */
    aw::smlq_sfw::telemetry::Logger::OpenFile(cwd.dir / "smlq_sfw.log", 16, 3);
    const aw::smlq_sfw::app::ChannelFactory factory =
        [](std::shared_ptr<aw::tobus::IEventBus>, const aw::smlq_sfw::core::TelegramConfig&,
           std::shared_ptr<aw::smlq_sfw::core::ITelemetry>, const aw::smlq_sfw::core::MediaConfig&,
           std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) -> aw::smlq_sfw::core::channel::ChannelParts {
        throw std::runtime_error("factory exploded");
    };
    REQUIRE(aw::smlq_sfw::app::run_with_signals(config, factory) == 3);
    aw::smlq_sfw::telemetry::Logger::Shutdown();

    const auto log = slurp(cwd.dir / "smlq_sfw.log");
    REQUIRE(log.contains("[critical]"));
    REQUIRE(log.contains("factory exploded"));
}

TEST_CASE("app: a config error returns its own exit code", "[app][run][E2E-CLI-03]") {
    ScratchCwd cwd;
    /* Placeholders from the mode templates: fail closed before any domain object exists. The record goes to the
       console only: a config that failed validation is not trusted for a log path either. */
    std::ofstream(cwd.dir / "config.json") << R"({"telegram": {"api_id": 0, "api_hash": "YOUR_API_HASH"}})";
    smlq_test::CaptureStdout capture;
    REQUIRE(run_app((cwd.dir / "config.json").string()) == 1);

    const auto console = capture.str();
    CHECK(console.contains("app: config error"));
    CHECK(console.contains("telegram.api_id must be > 0"));
    CHECK_FALSE(console.contains("YOUR_API_HASH"));
}

TEST_CASE("app: configured graph dispatches commands and stops brain between the channel's two shutdown steps",
          "[app][run]") {
    ScratchCwd cwd;
    smlq_test::ScratchDatabase db{"app"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    ManualStop stop;
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> sends{0};
    std::atomic<int> typings{0};
    std::mutex mutex;
    std::vector<std::string> order;
    std::shared_ptr<FakeChannel> keep;
    std::shared_ptr<aw::tobus::IEventBus> captured_bus;
    std::atomic<int> result{0};

    std::thread worker([&] {
        const aw::smlq_sfw::app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus> bus,
                                                              const aw::smlq_sfw::core::TelegramConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::ITelemetry>,
                                                              const aw::smlq_sfw::core::MediaConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) {
            captured_bus = bus;
            keep = std::make_shared<FakeChannel>(bus, stop, started, stopped, sends, typings, mutex, order);
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<ChannelOwner>(keep), nullptr, nullptr};
        };
        result.store(aw::smlq_sfw::app::run_configured(config, factory, stop));
    });

    while (!started.load())
        std::this_thread::yield();
    aw::smlq_sfw::core::channel::SendMessageCommand message;
    message.trace_id = "trace-message";
    message.message.chat_id = 42;
    message.message.text = "hello";
    captured_bus->publish(message);
    aw::smlq_sfw::core::channel::SendTypingCommand typing;
    typing.trace_id = "trace-typing";
    typing.chat_id = 42;
    captured_bus->publish(typing);
    captured_bus->drain().wait();
    REQUIRE(sends.load() == 1);
    REQUIRE(typings.load() == 1);
    /* A message the channel accepts reaches Brain, which answers with its typing indicator first: without
       orchestrator->start() in run_configured() nothing is subscribed and the bot goes silent. The run is stopped
       while the handler sits in its presence pause, so no LLM request is made here. */
    aw::smlq_sfw::core::channel::MessageReceivedEvent incoming;
    incoming.trace_id = "trace-incoming";
    incoming.message.chat_id = 42;
    incoming.message.message_id = 7;
    incoming.message.sender_user_id = 1;
    incoming.message.text = "hello";
    captured_bus->publish(incoming);
    const auto typing_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (typings.load() < 2 && std::chrono::steady_clock::now() < typing_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(typings.load() == 2);
    stop.request_stop();
    worker.join();
    REQUIRE(stopped.load());
    /* stop_accepting() before brain_stopped(), stop() after it: neither call may land on the wrong side of Brain. */
    {
        std::scoped_lock lock(mutex);
        REQUIRE(order == std::vector<std::string>{"accepting stopped", "channel stopped"});
    }
}

TEST_CASE("app: configured graph maps channel start failure", "[app][run]") {
    smlq_test::ScratchDatabase db{"app"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    ManualStop stop;
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> sends{0};
    std::atomic<int> typings{0};
    std::mutex mutex;
    std::vector<std::string> order;
    std::shared_ptr<FakeChannel> keep;
    std::atomic<int> result{0};
    std::thread worker([&] {
        const aw::smlq_sfw::app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus> bus,
                                                              const aw::smlq_sfw::core::TelegramConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::ITelemetry>,
                                                              const aw::smlq_sfw::core::MediaConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) {
            keep = std::make_shared<FakeChannel>(bus, stop, started, stopped, sends, typings, mutex, order, true);
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<ChannelOwner>(keep), nullptr, nullptr};
        };
        result.store(aw::smlq_sfw::app::run_configured(config, factory, stop));
    });
    worker.join();
    REQUIRE(result.load() == 3);
    REQUIRE(stopped.load());
}
TEST_CASE("app: SIGTERM stops configured application within bounded time", "[app][signal][E2E-CLI-04]") {
    ScratchCwd cwd;
    smlq_test::ScratchDatabase db{"app"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> sends{0};
    std::atomic<int> typings{0};
    std::mutex mutex;
    std::vector<std::string> order;
    std::shared_ptr<FakeChannel> keep;
    ManualStop stop;
    std::promise<int> result_promise;
    auto result = result_promise.get_future();

    aw::smlq_sfw::telemetry::Logger::Init("signal-test");
    std::thread worker([&] {
        const aw::smlq_sfw::app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus> bus,
                                                              const aw::smlq_sfw::core::TelegramConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::ITelemetry>,
                                                              const aw::smlq_sfw::core::MediaConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) {
            keep = std::make_shared<FakeChannel>(bus, stop, started, stopped, sends, typings, mutex, order);
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<ChannelOwner>(keep), nullptr, nullptr};
        };
        result_promise.set_value(aw::smlq_sfw::app::run_with_signals(config, factory));
    });

    /* Start-up is not what the case bounds: under a sanitizer on a loaded runner the graph is not up a second after
       the run began (CI failed here once), so the case waits for the channel's start for as long as the run lives and
       bounds what the product promises — the stop after the signal. */
    while (!started.load() && result.wait_for(std::chrono::milliseconds{10}) == std::future_status::timeout) {
    }
    REQUIRE(started.load());
    /* A second after its channel started the run is still up: nothing but the signal ends it. */
    REQUIRE(result.wait_for(std::chrono::seconds(1)) == std::future_status::timeout);
    REQUIRE(std::raise(SIGTERM) == 0);
    REQUIRE(result.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    REQUIRE(result.get() == 0);
    worker.join();
    REQUIRE(stopped.load());
    aw::smlq_sfw::telemetry::Logger::Shutdown();
}

/* A configured MCP server that is down contributes no tool and no failure: the graph still builds, its refresh thread
   fails open, and the reply the incoming message asks for is published to the channel. The model endpoint is the same
   closed loopback port, so the answer is the fixed fallback rather than a networked completion. */
TEST_CASE("app: a down MCP server still builds the graph and answers a reply", "[app][run][mcp]") {
    smlq_test::ScratchDatabase db{"app"};
    aw::smlq_sfw::core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    config.telegram.husband_user_id = 1;
    config.llm.providers.front().endpoint = "http://127.0.0.1:1";
    config.llm.embedding_providers.front().endpoint = "http://127.0.0.1:1";
    config.mcp.enabled = true;
    aw::smlq_sfw::core::McpServerSettings server;
    server.name = "down";
    server.transport = "http";
    server.endpoint = "http://127.0.0.1:1";
    config.mcp.servers = {server};
    ManualStop stop;
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> sends{0};
    std::atomic<int> typings{0};
    std::mutex mutex;
    std::vector<std::string> order;
    std::shared_ptr<FakeChannel> keep;
    std::shared_ptr<aw::tobus::IEventBus> captured_bus;
    std::atomic<int> result{0};
    std::thread worker([&] {
        const aw::smlq_sfw::app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus> bus,
                                                              const aw::smlq_sfw::core::TelegramConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::ITelemetry>,
                                                              const aw::smlq_sfw::core::MediaConfig&,
                                                              std::shared_ptr<aw::smlq_sfw::core::IAuditStore>) {
            captured_bus = bus;
            keep = std::make_shared<FakeChannel>(bus, stop, started, stopped, sends, typings, mutex, order);
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<ChannelOwner>(keep), nullptr, nullptr};
        };
        result.store(aw::smlq_sfw::app::run_configured(config, factory, stop));
    });
    while (!started.load())
        std::this_thread::yield();
    aw::smlq_sfw::core::channel::MessageReceivedEvent incoming;
    incoming.trace_id = "trace-incoming";
    incoming.message.chat_id = 42;
    incoming.message.message_id = 7;
    incoming.message.sender_user_id = 1;
    incoming.message.text = "hello";
    captured_bus->publish(incoming);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    while (sends.load() == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    stop.request_stop();
    worker.join();
    REQUIRE(sends.load() >= 1);
    REQUIRE(result.load() == 0);
    REQUIRE(stopped.load());
}
