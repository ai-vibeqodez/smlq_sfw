/** @file test_proactive_turn.cpp What an allowed intent becomes: one message from the reply's own pipeline, the
    activity gate in front of it, the duplicate and the failed generation that suppress it, and a stop that sends
    nothing */

#include "brain/orchestrator.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/config/facts.hpp"
#include "core/events/channel.hpp"
#include "core/events/proactive.hpp"
#include "core/events/turn.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;
namespace cllm = aw::smlq_sfw::core::llm;
namespace ch = aw::smlq_sfw::core::channel;
namespace events = aw::smlq_sfw::core::events;
namespace tasks = aw::tpl::threading::tasks;
namespace btesting = aw::smlq_sfw::brain::testing;

namespace {

/* The chat she writes first to; the engine's owner chat. */
constexpr core::ChatId kOwnerChat = 424242;

/* The instant the policy allowed the intent — 2026-01-15 12:00 UTC — which the turn's prompt and the activity gate are
   measured against. Cases offset from it; nothing here reads a clock. A function, because a time point's constructor
   may throw and a static one may not. */
core::Timestamp due_at() {
    return core::Timestamp{std::chrono::seconds{1'768'478'400}};
}

/* The store's one read, scripted: `history` is what `recent` answers, newest first as the store returns it. */
struct Store final : btesting::NullMemoryStore {
    std::vector<core::MemoryMessage> history;

    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        co_return history;
    }
};

/* The model: one fixed reply — or the failure a case scripts — and the last request, so a case reads the prompt the
   turn was built from. With a `gate` set, a generation parks in one-millisecond sleeps, which is how the shutdown case
   reaches a turn that is mid-generation. */
struct Model final : cllm::ILLMClient {
    std::mutex mu;
    std::string reply = "как ты сегодня?";
    std::optional<core::ErrorCode> fail;
    cllm::GenerateRequest last;
    std::atomic<int> calls{0};
    std::atomic<bool> entered{false};
    std::shared_ptr<btesting::Gate> gate;

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override {
        {
            std::scoped_lock lock(mu);
            last = request;
        }
        calls.fetch_add(1);
        if (gate) {
            entered.store(true);
            while (!gate->passed())
                co_await tasks::async_sleep(std::chrono::milliseconds{1}, cancel);
        }
        if (fail) co_return std::unexpected(core::Error{*fail, "scripted model failure", request.trace_id});
        co_return cllm::GenerateResponse{.reply = reply, .tool_calls = {}, .text = {}};
    }

    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest request) override {
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "no embeddings here", request.trace_id});
    }
};

/* What the bus delivered: the command's fields are only readable while the delivery holds the lock. */
struct Capture {
    std::mutex mu;
    std::vector<ch::SendMessageCommand> msgs;
};

/* The production shape with every real-time element replaced: the one turn pipeline, its handler, and the wall clock
   the activity gate measures the chat's newest message against. */
struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<Capture> cap = std::make_shared<Capture>();
    std::shared_ptr<btesting::RecordingTelemetry> telemetry = std::make_shared<btesting::RecordingTelemetry>();
    std::shared_ptr<Store> store = std::make_shared<Store>();
    std::shared_ptr<Model> model = std::make_shared<Model>();
    btesting::RecordingSleep sleep;
    aw::tpl::threading::CancellationTokenSource cancel;
    aw::tobus::Subscription sub;

    Rig() {
        const auto capture = cap;
        sub = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendMessageCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(capture->mu);
                capture->msgs.push_back(std::move(cmd));
                co_return;
            });
    }

    [[nodiscard]] std::shared_ptr<brain::TurnPipeline> make_pipeline() const {
        return std::make_shared<brain::TurnPipeline>(
            bus, telemetry, model, store, std::make_shared<brain::BudgetPromptBuilder>(),
            brain::create_personality_engine(store, telemetry), btesting::make_mood_engine(store, telemetry),
            btesting::make_attitude_engine(store, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), brain::ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{},
            btesting::FixedWallClock{due_at()});
    }

    [[nodiscard]] std::unique_ptr<brain::TurnHandler> make_handler() const {
        return std::make_unique<brain::TurnHandler>(make_pipeline());
    }

    /* One intent, translated as the app's intake translates it and handled to completion on this rig's token, then
       drained: the exception a stop would raise, or null. */
    std::exception_ptr run(brain::TurnHandler& handler, events::ProactiveIntentEvent intent) const {
        tasks::TaskGroup group;
        std::exception_ptr failure;
        tasks::co_spawn(group, handler.handle(events::request_for(intent), cancel.token()),
                        [&failure](std::exception_ptr ep) { failure = ep; });
        group.wait();
        bus->drain().wait();
        return failure;
    }

    [[nodiscard]] std::size_t sent() const {
        std::scoped_lock lock(cap->mu);
        return cap->msgs.size();
    }

    [[nodiscard]] int refusals(core::ProactiveSuppression reason) const {
        return telemetry->proactive_refusals.at(static_cast<std::size_t>(reason)).load();
    }
};

core::MemoryMessage stored(core::MessageId id, std::string text, core::MessageDirection direction, core::Timestamp at) {
    core::MemoryMessage message;
    message.chat_id = kOwnerChat;
    message.message_id = id;
    message.direction = direction;
    message.text = std::move(text);
    message.created_at = at;
    return message;
}

/* One intent as the engine publishes it: the owner's chat, its own sequence and the trace to find it by. */
events::ProactiveIntentEvent intent_for(core::TraceId trace, core::MessageId sequence = 1) {
    return events::ProactiveIntentEvent{trace, kOwnerChat, sequence, events::ProactiveTrigger::timer, due_at()};
}

} // namespace

/* An allowed intent is one message, generated and published by the same pipeline a reply runs: no reply-to, the intent's
   own trace, and the character's typo pass — which a case disables — on the way out. It reaches the bus through the
   run's wiring, which is what puts the translated request on the turn's one lane. */
TEST_CASE("brain: an accepted intent publishes exactly one message", "[brain][proactive][E2E-BRAIN-10]") {
    Rig r;
    /* Her own last word is the chat's newest message and it is old, so nothing keeps her from writing. */
    r.store->history = {
        stored(1, "спокойной ночи", core::MessageDirection::outgoing, due_at() - std::chrono::hours{8})};
    const auto intent = intent_for(core::SequentialTraceIdSource::for_index(11));

    auto orchestrator = std::make_unique<brain::Orchestrator>(r.bus, r.telemetry);
    orchestrator->add_handler<events::TurnRequestEvent>(r.make_handler());
    orchestrator->start();
    r.bus->publish(events::request_for(intent));
    REQUIRE(btesting::wait_until([&r] { return r.sent() == 1; }));
    orchestrator->stop();

    {
        std::scoped_lock lock(r.cap->mu);
        const auto& cmd = r.cap->msgs.at(0);
        REQUIRE(cmd.trace_id == intent.trace_id);
        REQUIRE(cmd.message.chat_id == kOwnerChat);
        REQUIRE(cmd.message.text == "как ты сегодня?");
        REQUIRE_FALSE(cmd.message.reply_to_message_id.has_value());
    }
    REQUIRE(r.telemetry->proactive_sends.load() == 1);
    REQUIRE(r.refusals(core::ProactiveSuppression::activity) == 0);
    /* The prompt is the stored window and then an instruction to write first — nothing to answer, and no message id
       claimed for it. */
    std::scoped_lock model_lock(r.model->mu);
    REQUIRE(r.model->last.messages.size() == 3);
    REQUIRE(r.model->last.messages.at(1).content == "спокойной ночи");
    REQUIRE(r.model->last.messages.back().role == "user");
    REQUIRE(r.model->last.messages.back().content.contains("пишешь"));
}

/* The activity gate: the next word belongs to the reply path while his message is fresh — `presence.chatting_window_min`
   minutes, ten by default — and the window is half-open, like every other bound in the phase. */
TEST_CASE("brain: his recent message hands the conversation to the reply path", "[brain][proactive][E2E-BRAIN-09]") {
    Rig r;
    SECTION("a message from five minutes ago suppresses the intent before any generation") {
        r.store->history = {stored(3, "привет", core::MessageDirection::incoming, due_at() - std::chrono::minutes{5})};
        auto handler = r.make_handler();
        REQUIRE(r.run(*handler, intent_for(core::SequentialTraceIdSource::for_index(1))) == nullptr);
        REQUIRE(r.sent() == 0);
        REQUIRE(r.model->calls.load() == 0);
        REQUIRE(r.refusals(core::ProactiveSuppression::activity) == 1);
        REQUIRE(r.telemetry->proactive_sends.load() == 0);
    }
    SECTION("once the window has passed the chat is hers to open") {
        r.store->history = {stored(3, "привет", core::MessageDirection::incoming, due_at() - std::chrono::minutes{10})};
        auto handler = r.make_handler();
        REQUIRE(r.run(*handler, intent_for(core::SequentialTraceIdSource::for_index(1))) == nullptr);
        REQUIRE(r.sent() == 1);
        REQUIRE(r.refusals(core::ProactiveSuppression::activity) == 0);
        REQUIRE(r.telemetry->proactive_sends.load() == 1);
    }
}

/* Saying the same thing twice unprompted is the one thing a companion may not do, so a text that repeats her own last
   message is dropped. The comparison is against what the store kept, i.e. the rendered reply. */
TEST_CASE("brain: a proactive turn that repeats her own last message is suppressed", "[brain][proactive]") {
    Rig r;
    r.store->history = {
        stored(2, "как ты сегодня?", core::MessageDirection::outgoing, due_at() - std::chrono::hours{8})};
    r.model->reply = "как ты сегодня?";
    auto handler = r.make_handler();
    REQUIRE(r.run(*handler, intent_for(core::SequentialTraceIdSource::for_index(1))) == nullptr);
    REQUIRE(r.sent() == 0);
    REQUIRE(r.refusals(core::ProactiveSuppression::duplicate) == 1);
    REQUIRE(r.telemetry->proactive_sends.load() == 0);
}

/* Only a reply takes the fallback: a message nobody asked for that says she cannot answer answers nothing, so the turn
   records the suppression instead of publishing anything. */
TEST_CASE("brain: a failed proactive generation is suppressed, not answered with the fallback", "[brain][proactive]") {
    Rig r;
    r.store->history = {
        stored(1, "спокойной ночи", core::MessageDirection::outgoing, due_at() - std::chrono::hours{8})};
    r.model->fail = core::ErrorCode::llm_unavailable;
    auto handler = r.make_handler();
    REQUIRE(r.run(*handler, intent_for(core::SequentialTraceIdSource::for_index(1))) == nullptr);
    REQUIRE(r.sent() == 0);
    REQUIRE(r.refusals(core::ProactiveSuppression::resource) == 1);
    REQUIRE(r.telemetry->proactive_sends.load() == 0);
}

/* A stop that lands mid-generation takes the turn with it: the exception is the runner's normal shutdown path, and
   nothing was published and nothing was counted — a cancelled occurrence is neither a send nor a suppression. */
TEST_CASE("brain: a stop before the publish sends nothing", "[brain][proactive]") {
    Rig r;
    r.store->history = {
        stored(1, "спокойной ночи", core::MessageDirection::outgoing, due_at() - std::chrono::hours{8})};
    r.model->gate = std::make_shared<btesting::Gate>();
    auto handler = r.make_handler();

    tasks::TaskGroup group;
    std::exception_ptr failure;
    tasks::co_spawn(
        group,
        handler->handle(events::request_for(intent_for(core::SequentialTraceIdSource::for_index(1))), r.cancel.token()),
        [&failure](std::exception_ptr ep) { failure = ep; });
    REQUIRE(btesting::wait_until([&r] { return r.model->entered.load(); }));
    r.cancel.cancel();
    group.wait();
    r.bus->drain().wait();

    bool cancelled = false;
    try {
        if (failure) std::rethrow_exception(failure);
    } catch (const aw::tpl::OperationCanceledException&) {
        cancelled = true;
    }
    REQUIRE(cancelled);
    REQUIRE(r.sent() == 0);
    REQUIRE(r.telemetry->proactive_sends.load() == 0);
    REQUIRE(r.refusals(core::ProactiveSuppression::resource) == 0);
    REQUIRE(r.refusals(core::ProactiveSuppression::duplicate) == 0);
}
