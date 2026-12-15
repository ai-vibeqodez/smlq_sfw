/** @file runtime_shutdown_test.cpp What runtime.cpp owns at the end of a run: the bus is drained once no publisher
    is left, the start guard is waited for, and a signal belongs to the run that installed the handler. */

#include "app/runtime.hpp"

#include "test_env.hpp"

#include "core/events/channel.hpp"
#include "telemetry/logger.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/tobus.hpp>

#include <csignal>

namespace app = aw::smlq_sfw::app;
namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

namespace {

/* run_configured() blocks the calling thread (its loop sleeps and its drains wait), so every case drives it from a
   thread of its own and gives up after this long rather than hanging the suite. */
constexpr auto kRunBudget = std::chrono::seconds(5);

/* The host's side of a run: whatever ends the loop, the runtime returns the code it observed. */
struct ManualStop final : app::StopSource {
    std::atomic<bool> requested{false};
    [[nodiscard]] bool stop_requested() const noexcept override { return requested.load(); }
    void request_stop() noexcept override { requested.store(true); }
};

/* A channel that runs until it is stopped: the runtime's own order needs nothing else from it. */
struct ManualChannel final : core::channel::IChannel {
    ManualChannel(std::atomic<bool>& started_value, std::atomic<bool>& stopped_value)
        : started(started_value),
          stopped(stopped_value) {}

    std::atomic<bool>& started;
    std::atomic<bool>& stopped;

    tasks::Task<void> start() override {
        started.store(true);
        co_return;
    }
    tasks::Task<void> stop() override {
        stopped.store(true);
        co_return;
    }
    void stop_accepting() override {}
};

/* A channel that reports a terminal failure from its own stop(), the way a TDLib close that beats the stop does:
   the delivery is spawned while the root is already shutting down. */
struct TerminalOnStopChannel final : core::channel::IChannel {
    TerminalOnStopChannel(std::shared_ptr<aw::tobus::IEventBus> event_bus, std::atomic<bool>& started_value)
        : bus(std::move(event_bus)),
          started(started_value) {}

    std::shared_ptr<aw::tobus::IEventBus> bus;
    std::atomic<bool>& started;

    tasks::Task<void> start() override {
        started.store(true);
        co_return;
    }
    tasks::Task<void> stop() override {
        bus->publish(core::channel::ChannelErrorEvent{"trace-terminal", core::ErrorCode::channel_connection_fail,
                                                      "tdlib closed"});
        co_return;
    }
    void stop_accepting() override {}
};

/* A channel whose start() only resolves once its stop() began, and fails then: the one window in which the start
   guard is still running while the root is already shutting down. */
struct LateFailChannel final : core::channel::IChannel {
    LateFailChannel(std::atomic<bool>& started_value, std::atomic<bool>& stopping_value)
        : started(started_value),
          stopping(stopping_value) {}

    std::atomic<bool>& started;
    std::atomic<bool>& stopping;

    tasks::Task<void> start() override {
        started.store(true);
        while (!stopping.load()) {
            co_await tasks::async_sleep(std::chrono::milliseconds{5});
        }
        throw std::runtime_error("start failed after the stop began");
    }
    tasks::Task<void> stop() override {
        stopping.store(true);
        co_return;
    }
    void stop_accepting() override {}
};

/* The logger runtime.cpp writes through; run_with_signals() performs no setup of its own. */
struct ScopedLogger {
    ScopedLogger() { aw::smlq_sfw::telemetry::Logger::Init("runtime-shutdown-test"); }
    ~ScopedLogger() { aw::smlq_sfw::telemetry::Logger::Shutdown(); }
    ScopedLogger(const ScopedLogger&) = delete;
    ScopedLogger& operator=(const ScopedLogger&) = delete;
};

} // namespace

TEST_CASE("app: a terminal event published during shutdown is delivered before the run returns", "[app][run]") {
    ScopedLogger logger;
    smlq_test::ScratchDatabase db{"runtime"};
    core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    ManualStop stop;
    std::atomic<bool> started{false};
    std::promise<int> code;
    auto result = code.get_future();

    std::thread worker([&] {
        const app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus> bus, const core::TelegramConfig&,
                                                std::shared_ptr<core::ITelemetry>, const core::MediaConfig&,
                                                std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<TerminalOnStopChannel>(bus, started),
                                                             nullptr, nullptr};
        };
        code.set_value(app::run_configured(config, factory, stop));
    });
    while (!started.load())
        std::this_thread::yield();
    stop.request_stop();
    REQUIRE(result.wait_for(kRunBudget) == std::future_status::ready);
    worker.join();

    /* The event is published from inside channel->stop(): the root's last drain runs the handler before returning,
       so the terminal code is what the run reports rather than the zero it saw before the channel stopped. */
    REQUIRE(result.get() == app::kExitChannelTerminated);
}

TEST_CASE("app: a start that outlives the channel stop is finished before the run returns", "[app][run]") {
    ScopedLogger logger;
    smlq_test::ScratchDatabase db{"runtime"};
    core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    ManualStop stop;
    std::atomic<bool> started{false};
    std::atomic<bool> stopping{false};
    std::promise<int> code;
    auto result = code.get_future();

    std::thread worker([&] {
        const app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&,
                                                std::shared_ptr<core::ITelemetry>, const core::MediaConfig&,
                                                std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<LateFailChannel>(started, stopping),
                                                             nullptr, nullptr};
        };
        code.set_value(app::run_configured(config, factory, stop));
    });
    while (!started.load())
        std::this_thread::yield();
    stop.request_stop();
    REQUIRE(result.wait_for(kRunBudget) == std::future_status::ready);
    worker.join();

    /* Waiting for the guard after the channel stop is what puts the failure it raised during the teardown into the
       exit code — and what keeps it off the channel the run just released. */
    REQUIRE(stopping.load());
    REQUIRE(result.get() == app::kExitFatal);
}

TEST_CASE("app: a signal that ended one run does not stop the next", "[app][signal]") {
    ScopedLogger logger;
    smlq_test::ScratchDatabase db{"runtime"};
    core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();

    /* First run: nothing but SIGTERM ends it. */
    {
        std::atomic<bool> started{false};
        std::atomic<bool> stopped{false};
        std::promise<int> code;
        auto result = code.get_future();
        std::thread worker([&] {
            const app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&,
                                                    std::shared_ptr<core::ITelemetry>, const core::MediaConfig&,
                                                    std::shared_ptr<core::IAuditStore>) {
                return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<ManualChannel>(started, stopped),
                                                                 nullptr, nullptr};
            };
            code.set_value(app::run_with_signals(config, factory));
        });
        while (!started.load())
            std::this_thread::yield();
        REQUIRE(std::raise(SIGTERM) == 0);
        REQUIRE(result.wait_for(kRunBudget) == std::future_status::ready);
        worker.join();
        REQUIRE(result.get() == app::kExitOk);
        REQUIRE(stopped.load());
    }

    /* Second run: the number the first run stored belongs to the first run's own source, so this one does not stop
       on a signal it never received — it runs until its own SIGTERM arrives. */
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::promise<int> code;
    auto result = code.get_future();
    std::thread worker([&] {
        const app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus>, const core::TelegramConfig&,
                                                std::shared_ptr<core::ITelemetry>, const core::MediaConfig&,
                                                std::shared_ptr<core::IAuditStore>) {
            return aw::smlq_sfw::core::channel::ChannelParts{std::make_unique<ManualChannel>(started, stopped), nullptr,
                                                             nullptr};
        };
        code.set_value(app::run_with_signals(config, factory));
    });
    /* A start-up is never bounded by wall-clock: the case waits for the channel's start for as long as the run
       lives, and reads the second run's liveness from that moment. */
    while (!started.load() && result.wait_for(std::chrono::milliseconds{10}) == std::future_status::timeout) {
    }
    REQUIRE(started.load());
    REQUIRE(result.wait_for(std::chrono::milliseconds{300}) == std::future_status::timeout);
    REQUIRE_FALSE(stopped.load());
    REQUIRE(std::raise(SIGTERM) == 0);
    REQUIRE(result.wait_for(kRunBudget) == std::future_status::ready);
    worker.join();
    REQUIRE(result.get() == app::kExitOk);
    REQUIRE(stopped.load());
}
