/** @file live_fixture.hpp StreamingLlm, LiveTelemetry, Rig and Run — the reply pipeline over a model that streams by
    script, for the live reply's cases and their three E2E-LIVE graph cases */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_LIVE_FIXTURE_HPP
#define BRAIN_TESTS_LIVE_FIXTURE_HPP

/* Test support for the live reply. Lives in tests/: it is the production pipeline with every collaborator injected
   and every real-time element replaced by a deterministic one, except the model's stream, which is handed over delta
   by delta from a pool thread — as the client's worker thread hands it over — and held between two deltas so a case
   can read the bus while the reply is still being written. */

#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/proactive.hpp"
#include "core/events/turn.hpp"
#include "core/trace_id.hpp"

#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/detail/cancelable_sleep_awaiter.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <exception>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::testing::live {

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;
namespace cllm = aw::smlq_sfw::core::llm;
namespace ch = aw::smlq_sfw::core::channel;
namespace events = aw::smlq_sfw::core::events;
namespace tasks = aw::tpl::threading::tasks;
namespace btesting = aw::smlq_sfw::brain::testing;

using Texts = std::vector<std::string>;

/* Two sentences over the forty characters, each followed by the blank that makes its end a cut once the text after
   it has arrived, and a reply that is only its tail. A piece is its sentence without that blank. */
constexpr std::string_view kFirstPiece = "The first sentence is long enough to leave while she writes.";
constexpr std::string_view kSecondPiece = "The second sentence is long enough to leave the same way.";
constexpr std::string_view kFirst = "The first sentence is long enough to leave while she writes. ";
constexpr std::string_view kSecond = "The second sentence is long enough to leave the same way. ";
constexpr std::string_view kWhole =
    "The first sentence is long enough to leave while she writes. The second sentence is long enough to leave the same "
    "way. Tail.";

/* The scripted and the expected texts, as the strings the model and the capture hold. */
inline Texts texts(std::initializer_list<std::string_view> items) {
    return Texts{items.begin(), items.end()};
}

/* The model, streaming by script: each delta is handed over and the stream then waits until the case lets it go on
   (`written` is how many deltas went out, `released` how many were allowed to finish) — the hand-off by which a case
   reads the bus while the reply is still being written. The buffered call answers `buffered`, for a turn that is
   asked whole. */
struct StreamingLlm final : cllm::ILLMClient {
    std::vector<std::string> deltas;
    std::string buffered = "model says hi";
    std::optional<core::ErrorCode> fail_with;
    std::atomic<int> written{0};
    std::atomic<int> released{0};
    std::atomic<int> streams{0};
    std::atomic<int> generates{0};
    std::atomic<int> mood_calls{0};

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        if (request.response_schema == cllm::ResponseSchema::attitude) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralAttitudeAnswer}};
        }
        if (request.response_schema == cllm::ResponseSchema::mood) {
            ++mood_calls;
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralMoodAnswer}};
        }
        ++generates;
        co_return cllm::GenerateResponse{
            .reply = buffered, .tool_calls = {}, .text = {}, .prompt_tokens = 5, .completion_tokens = 2};
    }

    /* Runs on a pool thread while the turn is suspended elsewhere, as the client's worker thread does. */
    [[nodiscard]] tasks::Task<std::expected<std::string, core::Error>>
    generate_streaming(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                       cllm::delta_fn on_delta) override {
        ++streams;
        std::string text;
        for (const auto& delta : deltas) {
            on_delta(delta);
            text += delta;
            const int index = written.fetch_add(1);
            while (released.load() <= index)
                co_await tasks::async_sleep(std::chrono::milliseconds{1}, cancel);
        }
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted stream failure", request.trace_id});
        }
        co_return text;
    }

    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest) override {
        co_return cllm::EmbeddingResponse{.model = "scripted-embed", .vector = {1.0F, 0.0F}};
    }
};

/* What the live delivery reported: the three `reply_chunks_total` series, the stream failures and the first-token
   observation, one slot per `core::ReplyStatus`. */
struct LiveTelemetry final : core::ITelemetry {
    std::array<std::atomic<int>, 3> chunks{};
    std::atomic<int> stream_failures{0};
    std::atomic<int> first_tokens{0};
    std::atomic<int> proactive{0};

    void reply_chunk(core::ReplyStatus status) override { chunks.at(static_cast<std::size_t>(status))++; }
    void reply_stream_failure() override { ++stream_failures; }
    void observe_llm_first_token(std::chrono::duration<double>) override { ++first_tokens; }
    void proactive_sent() override { ++proactive; }
};

/* The executor of a turn that has a tool to call: a catalog with one tool, which no case runs. */
struct TooledExecutor final : core::IToolExecutor {
    [[nodiscard]] core::ToolCatalog list_tools(core::TraceId) const override {
        return core::ToolCatalog{.version = 1,
                                 .specs = {core::ToolSpec{"look", "a tool", R"({"type":"object"})", "поиск"}}};
    }
    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation, aw::tpl::threading::CancellationToken) override {
        co_return std::expected<core::ToolResult, core::Error>{core::ToolResult{"", "unused", false}};
    }
};

/* The production sleeper: the real async_sleep, so a pause really waits — and really throws when the token fires. */
struct SuspendingSleep {
    [[nodiscard]] aw::tpl::threading::tasks::detail::CancelableSleepAwaiter
    operator()(std::chrono::milliseconds delay, aw::tpl::threading::CancellationToken token) const {
        return {delay, token};
    }
};

/* The burst's own presence pause is nothing; every pause behind it is long enough for a case to cancel the turn
   inside it. */
struct LongAfterTheFirstDelay final : brain::EchoDelayPolicy {
    std::atomic<int> picks{0};
    [[nodiscard]] std::chrono::milliseconds pick() override {
        return picks.fetch_add(1) == 0 ? std::chrono::milliseconds{0} : std::chrono::seconds{60};
    }
};

[[nodiscard]] inline std::shared_ptr<brain::EchoDelayPolicy> fixed(std::chrono::milliseconds value) {
    return std::make_shared<btesting::FixedDelay>(value);
}

/* A policy with the shipped range and a scripted sequence of draws, the last one repeating: what a case pins the
 * pacing arithmetic with — the draw, the lower end of the range it comes from, and the pause the pipeline asks for.
 * One turn draws from one coroutine, so the cursor needs no lock. */
struct ScriptedRangeDelay final : brain::EchoDelayPolicy {
    std::vector<std::chrono::milliseconds> draws{std::chrono::milliseconds{1500}};
    std::size_t next = 0;
    [[nodiscard]] std::chrono::milliseconds pick() override {
        const auto drawn = draws.at(std::min(next, draws.size() - 1));
        ++next;
        return drawn;
    }
    [[nodiscard]] std::chrono::milliseconds minimum() const override { return std::chrono::milliseconds{1500}; }
};

/* What reached the bus: the messages and the typing indicators, pushed from the pool thread and read under the
   lock. */
struct Capture {
    std::mutex mu;
    std::vector<ch::SendMessageCommand> msgs;
    std::vector<ch::SendTypingCommand> typing;

    [[nodiscard]] Texts texts() {
        std::scoped_lock lock(mu);
        Texts out;
        for (const auto& message : msgs)
            out.push_back(message.message.text);
        return out;
    }
    [[nodiscard]] std::size_t sent() {
        std::scoped_lock lock(mu);
        return msgs.size();
    }
    [[nodiscard]] std::size_t typed() {
        std::scoped_lock lock(mu);
        return typing.size();
    }
};

struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<Capture> cap = std::make_shared<Capture>();
    std::shared_ptr<LiveTelemetry> telemetry = std::make_shared<LiveTelemetry>();
    std::shared_ptr<StreamingLlm> llm = std::make_shared<StreamingLlm>();
    std::shared_ptr<btesting::NullMemoryStore> memory = std::make_shared<btesting::NullMemoryStore>();
    std::shared_ptr<btesting::TestPromptSource> prompt_source =
        std::make_shared<btesting::TestPromptSource>("companion");
    btesting::RecordingSleep sleep;
    aw::tobus::Subscription sub_msg;
    aw::tobus::Subscription sub_typing;

    Rig() {
        const auto capture = cap;
        sub_msg = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendMessageCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lk(capture->mu);
                capture->msgs.push_back(std::move(cmd));
                co_return;
            });
        sub_typing = bus->subscribe<ch::SendTypingCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendTypingCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lk(capture->mu);
                capture->typing.push_back(std::move(cmd));
                co_return;
            });
    }

    /* The reply path only — no facts tail, no deferral, no media — with the pause policy, the sleeper, the setting,
       the catalog a case chooses and, last, one refill period of the chat's `sendMessage` quota: the floor the pause
       behind a later piece is moved up to, and nothing (zero) for a rig with no limiter. */
    template <class Sleeper>
    [[nodiscard]] std::unique_ptr<brain::TurnHandler>
    handler(Sleeper&& sleeper, std::shared_ptr<brain::EchoDelayPolicy> delay, bool live = true,
            std::shared_ptr<core::IToolExecutor> tools = {}, std::chrono::milliseconds chat_quota_refill = {}) const {
        return std::make_unique<brain::TurnHandler>(std::make_shared<brain::TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<brain::BudgetPromptBuilder>(),
            brain::create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry), prompt_source,
            brain::ReplyStyle{false, {}}, std::move(delay), brain::sleep_fn{std::forward<Sleeper>(sleeper)},
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{}, btesting::FixedWallClock{},
            std::shared_ptr<core::IDeferredTurnStore>{}, core::PresenceConfig{}, brain::next_quiet_end_fn{},
            std::move(tools), core::LlmToolsConfig{}, std::shared_ptr<core::channel::IChannelQueries>{},
            std::shared_ptr<core::media::ITranscriber>{}, std::shared_ptr<core::media::IImageDescriber>{}, live,
            std::shared_ptr<brain::ToolIndex>{}, brain::nonce_fn{}, /*rerank_enabled=*/false,
            std::shared_ptr<core::IConfirmationCheckpoint>{}, std::shared_ptr<core::ITurnTraceWriter>{},
            chat_quota_refill));
    }
};

/* One turn in flight: the handler's coroutine on the pool, owned by the group. The handler outlives the spawn, and
   the destructor is what ends the turn. */
struct Run {
    tasks::TaskGroup group;
    std::unique_ptr<brain::TurnHandler> handler;
    std::exception_ptr failure;
    aw::tpl::threading::CancellationTokenSource cancel;

    Run(std::unique_ptr<brain::TurnHandler> owned, events::TurnRequestEvent turn)
        : handler(std::move(owned)) {
        tasks::co_spawn(group,
                        handler->handle_batch(std::deque<events::TurnRequestEvent>{std::move(turn)}, cancel.token()),
                        [this](std::exception_ptr error) { failure = std::move(error); });
    }
    /* A case that failed on the way still ends its turn: the token stops a stream the model is holding. */
    ~Run() {
        cancel.cancel();
        group.wait();
    }
    /* The turn ended and nothing it threw is waiting. */
    void finish() {
        group.wait();
        REQUIRE(failure == nullptr);
    }
    /* The turn ended the way shutdown ends a generation in flight: the loop's own exception. */
    void finish_cancelled() {
        group.wait();
        REQUIRE(failure != nullptr);
        /* Asserted by hand rather than through REQUIRE_THROWS_AS: `std::rethrow_exception` is `[[noreturn]]`, so the
           statement a Catch2 macro expands after the call is unreachable code (MSVC C4702, an error under /WX). */
        bool cancelled = false;
        try {
            std::rethrow_exception(failure);
        } catch (const aw::tpl::OperationCanceledException&) {
            cancelled = true;
        }
        REQUIRE(cancelled);
    }
};

/* The turn the intake publishes for one accepted message. */
inline events::TurnRequestEvent inbound(core::MessageId id, std::string text) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
    evt.message.chat_id = 77;
    evt.message.message_id = id;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

/* One approved intent, translated the same way: a turn with nothing to answer. */
inline events::TurnRequestEvent proactive() {
    return events::request_for(events::ProactiveIntentEvent{std::string{"0123456789abcdef"}, 77, 3,
                                                            events::ProactiveTrigger::timer, core::Timestamp{}});
}

inline core::TraceId turn_trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

/* The pauses the turn asked for, in order. */
inline std::chrono::milliseconds asked_at(const btesting::RecordingSleep& sleep, std::size_t index) {
    std::scoped_lock lock(*sleep.mu);
    return sleep.asked->at(index);
}
inline std::size_t asked_count(const btesting::RecordingSleep& sleep) {
    std::scoped_lock lock(*sleep.mu);
    return sleep.asked->size();
}

/* The first log line at any level that carries `what`, or empty. */
inline std::string any_line_containing(btesting::LogCapture& logs, std::string_view what) {
    for (const auto level : {spdlog::level::trace, spdlog::level::debug, spdlog::level::info, spdlog::level::warn,
                             spdlog::level::err, spdlog::level::critical}) {
        if (auto line = logs.line_containing(level, what); !line.empty()) return line;
    }
    return {};
}

} // namespace aw::smlq_sfw::brain::testing::live

#endif // BRAIN_TESTS_LIVE_FIXTURE_HPP
