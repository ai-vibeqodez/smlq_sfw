/** @file runtime_shutdown_test.cpp What runtime.cpp owns at the end of a run: the bus is drained once no publisher
    is left, the start guard is waited for, a signal belongs to the run that installed the handler, and a voice note
    whose call was still waiting is not sent after the stop. */

#include "app/runtime.hpp"

#include "test_env.hpp"

#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/media/imedia.hpp"
#include "telemetry/logger.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/tobus.hpp>

#include <csignal>

namespace app = aw::smlq_sfw::app;
namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;

namespace {

/* run_configured() blocks the calling thread (its loop sleeps and its drains wait), so every case drives it from a
    thread of its own and gives up after this long rather than hanging the suite. */
constexpr auto kRunBudget = std::chrono::seconds{5};

/* The husband the voice case's message comes from, in a chat of his own. */
constexpr core::UserId kHusband = 5151;
constexpr core::ChatId kChat = 77;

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

/* The model the voice case scripts: the one generation that may call a tool asks for a voice note, and every other
   generation answers with text or with the neutral object its schema asks for — enough for a turn to reach
   `record_audio`, and no further. */
struct VoiceModel final : core::llm::ILLMClient {
    std::atomic<bool> asked{false};

    [[nodiscard]] tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, threading::CancellationToken) override {
        core::llm::GenerateResponse response;
        switch (request.response_schema) {
        case core::llm::ResponseSchema::facts:
            response.text = R"({"facts":[]})";
            break;
        case core::llm::ResponseSchema::mood:
            response.text = R"({"valence_delta":0.0,"arousal_delta":0.0,"energy_delta":0.0})";
            break;
        case core::llm::ResponseSchema::attitude:
            response.text = R"({"closeness_delta":0.0,"trust_delta":0.0})";
            break;
        case core::llm::ResponseSchema::photo_prompt:
            response.text = R"({"prompt":"P","negative_prompt":"N"})";
            break;
        case core::llm::ResponseSchema::photo_verdict:
            response.text = R"({"accepted":true,"fix":""})";
            break;
        case core::llm::ResponseSchema::reply:
            if (!request.tools.empty() && !asked.exchange(true)) {
                response.tool_calls = {core::ToolCall{"call_1", "record_audio", R"({"text":"привет"})"}};
            } else {
                response.reply = "готово";
            }
            break;
        }
        co_return response;
    }

    [[nodiscard]] tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest) override {
        co_return core::llm::EmbeddingResponse{.model = "embed-test", .vector = {1.0F}};
    }
};

/* A synthesis that answers only once the case opens its gate, whatever token the call handed it: the `record_audio`
   call stays in flight — past the run's own stop — for as long as the case needs. `done` says the gate opened and the
   answer was made. */
struct HeldVoice final : core::media::ITTSClient {
    std::atomic<bool> entered{false};
    std::atomic<bool> done{false};
    threading::CancellationTokenSource gate;

    void open() { gate.cancel(); }

    [[nodiscard]] tasks::Task<std::expected<core::media::SpeechResponse, core::Error>>
    synthesize(core::media::SpeechRequest, threading::CancellationToken) override {
        entered.store(true, std::memory_order_release);
        bool opened = false;
        try {
            co_await tasks::async_sleep(std::chrono::hours{24}, gate.token());
        } catch (const aw::tpl::OperationCanceledException&) {
            /* The gate is what ended the wait: the late answer, not a cancelled synthesis. */
            opened = true;
        }
        done.store(opened, std::memory_order_release);
        co_return core::media::SpeechResponse{.audio = "OggS-the-late-note", .container = "audio/ogg"};
    }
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

/* A `record_audio` call still waiting for its note when the stop comes: the lane is cancelled and joined, the run
   returns, and the note that arrives after it — the synthesizer answers late — is dropped by the provider, which by
   then resumes on a graph that is gone. No voice note reaches the bus: a subscription of the case's own, still
   listening after the run, counts every one that would. */
TEST_CASE("app: a stop with a record_audio call in flight sends no voice note", "[app][run]") {
    ScopedLogger logger;
    smlq_test::ScratchDatabase db{"runtime"};
    core::Config config;
    config.telemetry_enabled = false;
    config.storage.path = db.path();
    config.telegram.husband_user_id = kHusband;
    config.brain.live_reply = false;
    config.facts.enabled = false;
    /* Vision off, so `take_photo` is not registered: a three-tool catalog is exposed whole, and the model's call
       names the tool directly rather than through the retrieval metatool. */
    config.media.vision_enabled = false;
    ManualStop stop;
    const auto model = std::make_shared<VoiceModel>();
    const auto speech = std::make_shared<HeldVoice>();
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> voices{0};
    std::shared_ptr<aw::tobus::IEventBus> bus;
    std::optional<aw::tobus::Subscription> listening;
    std::promise<int> code;
    auto result = code.get_future();

    std::thread worker([&] {
        const app::ChannelFactory factory = [&](std::shared_ptr<aw::tobus::IEventBus> event_bus,
                                                const core::TelegramConfig&, std::shared_ptr<core::ITelemetry>,
                                                const core::MediaConfig&, std::shared_ptr<core::IAuditStore>) {
            bus = event_bus;
            return core::channel::ChannelParts{std::make_unique<ManualChannel>(started, stopped), nullptr, nullptr};
        };
        app::RunOptions options;
        options.llm = model;
        options.tts = speech;
        code.set_value(app::run_configured(config, factory, stop, options));
    });
    while (!started.load())
        std::this_thread::yield();
    /* The case's own ear on the bus: listening before the message goes out, and still after the run returned — the
       channel's subscriptions are gone by then — so a note published late is counted here, not merely crashed on. */
    listening = bus->subscribe<core::channel::SendVoiceCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [&voices](core::channel::SendVoiceCommand) -> tasks::Task<void> {
            voices.fetch_add(1);
            co_return;
        });
    /* The husband asks for a note in a chat of his own; the turn reaches the voice tool behind its presence pause. */
    core::channel::MessageReceivedEvent incoming;
    incoming.trace_id = "trace-voice";
    incoming.message.chat_id = kChat;
    incoming.message.message_id = 7;
    incoming.message.sender_user_id = kHusband;
    incoming.message.text = "скажи привет";
    bus->publish(incoming);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    while (!speech->entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    REQUIRE(speech->entered.load());
    stop.request_stop();
    REQUIRE(result.wait_for(std::chrono::seconds{15}) == std::future_status::ready);
    worker.join();
    REQUIRE(result.get() == app::kExitOk);
    REQUIRE(stopped.load());

    /* The synthesis ends after the run did: the provider resumes, reads its token and drops the note. The pause is
       for that resumption; the drain is for the delivery a published note would have started. */
    speech->open();
    for (auto waited = 0; waited < 1000 && !speech->done.load(); ++waited)
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    REQUIRE(speech->done.load());
    std::this_thread::sleep_for(std::chrono::milliseconds{200});
    bus->drain().wait();
    CHECK(voices.load() == 0);
    listening.reset();
}
