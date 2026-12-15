/** @file test_mood_delta.cpp the reply's second tail: one bounded mood proposal over the burst, the parsed delta the
    engine clamps, and the one Warn and one error status an answer outside the schema produces */

#include "brain/mood.hpp"
#include "brain/turn_pipeline.hpp"

#include "core/events/channel.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace btesting = aw::smlq_sfw::brain::testing;
namespace ch = aw::smlq_sfw::core::channel;
namespace events = aw::smlq_sfw::core::events;
namespace cllm = aw::smlq_sfw::core::llm;
namespace tasks = aw::tpl::threading::tasks;

namespace aw::smlq_sfw::brain {
namespace {

constexpr core::ChatId kChat = 77;
constexpr core::UserId kHusband = 424242;
constexpr std::size_t kErrorLabel = static_cast<std::size_t>(core::MoodLabel::error);
constexpr std::size_t kHappyLabel = static_cast<std::size_t>(core::MoodLabel::happy);

/* The store's mood surface, scripted: `row` is what a read answers and what a successful write keeps, the two failures
   are the store's error paths and `writes` is what the engine wrote. */
struct MoodStore final : btesting::NullMemoryStore {
    std::optional<core::MoodRecord> row;
    std::optional<core::ErrorCode> read_fail;
    std::optional<core::ErrorCode> write_fail;
    int writes = 0;

    [[nodiscard]] tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId trace_id, core::ChatId) override {
        if (read_fail) {
            co_return std::unexpected(core::Error{*read_fail, "scripted mood read failure", trace_id});
        }
        co_return row;
    }

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save_mood_state(core::TraceId trace_id,
                                                                                core::MoodRecord record) override {
        if (write_fail) {
            co_return std::unexpected(core::Error{*write_fail, "scripted mood write failure", trace_id});
        }
        ++writes;
        row = record;
        co_return std::expected<void, core::Error>{};
    }
};

/* The model, scripted per schema: a fixed reply, an empty facts answer and `mood_answer` for the proposal, whose
   request is recorded along with the order the schemas were asked in. `on_mood` is how the shutdown case cancels the
   call the way `LlamaClient` does, from inside it. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::mutex mu;
    cllm::GenerateRequest last_mood;
    std::vector<cllm::ResponseSchema> schemas;
    std::string mood_answer = std::string{btesting::kNeutralMoodAnswer};
    std::optional<core::ErrorCode> mood_fail;
    std::function<void()> on_mood;
    int mood_calls = 0;

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override {
        if (request.response_schema != cllm::ResponseSchema::mood) {
            std::scoped_lock lock(mu);
            schemas.push_back(request.response_schema);
            co_return cllm::GenerateResponse{.reply = "model says hi", .tool_calls = {}, .text = R"({"facts": []})"};
        }
        {
            std::scoped_lock lock(mu);
            ++mood_calls;
            schemas.push_back(request.response_schema);
            last_mood = request;
        }
        if (on_mood) on_mood();
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        if (mood_fail) co_return std::unexpected(core::Error{*mood_fail, "scripted failure", request.trace_id});
        co_return cllm::GenerateResponse{.reply = {}, .tool_calls = {}, .text = mood_answer};
    }

    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest) override {
        co_return cllm::EmbeddingResponse{.model = "scripted-embed", .vector = {1.0F, 0.0F}};
    }
};

struct Capture {
    std::mutex mu;
    std::vector<ch::SendMessageCommand> msgs;
};

struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<Capture> cap = std::make_shared<Capture>();
    std::shared_ptr<btesting::RecordingTelemetry> telemetry = std::make_shared<btesting::RecordingTelemetry>();
    std::shared_ptr<ScriptedLlm> llm = std::make_shared<ScriptedLlm>();
    std::shared_ptr<MoodStore> memory = std::make_shared<MoodStore>();
    btesting::RecordingSleep sleep;
    aw::tpl::threading::CancellationTokenSource cancel;
    aw::tobus::Subscription sub_msg;

    Rig() {
        const auto capture = cap;
        sub_msg = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendMessageCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lk(capture->mu);
                capture->msgs.push_back(std::move(cmd));
                co_return;
            });
    }

    /* The real mood engine over this rig's store: the clamp and the write are what the case is about, so only the
       client is scripted. The epoch clock makes the elapsed-time step zero, so the state is the delta exactly. */
    [[nodiscard]] std::unique_ptr<TurnHandler> make_handler(core::FactsConfig facts = {}) const {
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep, facts, kHusband,
            btesting::FakeClock{}, btesting::FixedWallClock{}));
    }

    /* The handler, run to completion on this rig's token, then the bus drained: a reply and its tails, or the
       exception the runner would catch. */
    std::exception_ptr run(TurnHandler& handler, std::deque<events::TurnRequestEvent> batch) const {
        tasks::TaskGroup group;
        std::exception_ptr failure;
        tasks::co_spawn(group, handler.handle_batch(std::move(batch), cancel.token()),
                        [&failure](std::exception_ptr ep) { failure = ep; });
        group.wait();
        bus->drain().wait();
        return failure;
    }
};

/* The turn the intake publishes for one accepted message (core/events/turn.hpp), so the rig drives the handler with
   what the bus carries. */
events::TurnRequestEvent message(core::MessageId message_id, std::string text) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(message_id));
    evt.message.chat_id = kChat;
    evt.message.message_id = message_id;
    evt.message.sender_user_id = kHusband;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

std::deque<events::TurnRequestEvent> burst() {
    return std::deque<events::TurnRequestEvent>{message(1, "пью только зелёный чай"), message(2, "и я инженер")};
}

std::string mood_json(double valence, double arousal, double energy) {
    return nlohmann::json{{"valence_delta", valence}, {"arousal_delta", arousal}, {"energy_delta", energy}}.dump();
}

/* The reply is always delivered, whatever the proposal did: what the channel got is asserted in every case. */
void reply_published(const Rig& r) {
    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->msgs.size() == 1);
    REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    REQUIRE(r.cap->msgs.at(0).message.chat_id == kChat);
}

} // namespace

/* One extra call, after the reply: the proposal's own schema, a ten-second deadline with no retry, 64 output tokens
   and the same burst the extraction reads — and the answer moves the state by the delta it proposed. */
TEST_CASE("brain: a reply is followed by one bounded mood proposal over the burst", "[brain][mood]") {
    Rig r;
    auto handler = r.make_handler();
    /* Quarters, so the sums below are exact in binary and the assertions are equalities, not approximations. */
    r.llm->mood_answer = mood_json(0.25, 0.25, -0.25);
    REQUIRE(r.run(*handler, burst()) == nullptr);

    reply_published(r);
    REQUIRE(r.llm->mood_calls == 1);
    /* Two loads of the row: the prompt's own read of the state for the style section, and the one inside the update. */
    REQUIRE(r.telemetry->mood_loads.load() == 2);
    REQUIRE(r.telemetry->mood_updates.at(kHappyLabel).load() == 1);
    REQUIRE(r.telemetry->mood_updates.at(kErrorLabel).load() == 0);
    REQUIRE(r.telemetry->mood_proposals.at(static_cast<std::size_t>(core::MoodProposal::applied)).load() == 1);

    std::scoped_lock lock(r.llm->mu);
    const auto& request = r.llm->last_mood;
    REQUIRE(request.response_schema == cllm::ResponseSchema::mood);
    /* The plan's bound: ten seconds, no retry, and an output reserve that holds three numbers. */
    REQUIRE(request.bound.has_value());
    const auto bound = request.bound.value_or(cllm::GenerateBound{});
    REQUIRE(bound.timeout == std::chrono::milliseconds{10'000});
    REQUIRE(bound.retries == 0);
    REQUIRE(bound.max_tokens == 64);
    /* The static prefix, the instruction and the burst: his words, not the reply the model just invented. */
    REQUIRE(request.messages.size() == 3);
    REQUIRE(request.messages.at(0).role == "system");
    REQUIRE(request.messages.at(0).content == "you are a companion");
    REQUIRE(request.messages.at(1).role == "system");
    REQUIRE(request.messages.at(1).content.contains("valence_delta"));
    REQUIRE(request.messages.at(2).role == "user");
    REQUIRE(request.messages.at(2).content == "пью только зелёный чай\nи я инженер");

    /* The state the engine clamped and persisted: the baseline plus the delta, under the epoch instant. */
    REQUIRE(r.memory->writes == 1);
    REQUIRE(r.memory->row.has_value());
    const auto stored = r.memory->row.value_or(core::MoodRecord{});
    REQUIRE(stored.chat_id == kChat);
    REQUIRE(stored.valence == 0.25);
    REQUIRE(stored.arousal == 0.75);
    REQUIRE(stored.energy == 0.25);
    REQUIRE(stored.updated_at == core::Timestamp{});
}

/* The model proposes, the engine decides: a delta that would leave the bounds is clamped at them, not refused. */
TEST_CASE("brain: a proposal that would leave the bounds is clamped by the engine", "[brain][mood]") {
    Rig r;
    auto handler = r.make_handler();
    r.memory->row = core::MoodRecord{
        .chat_id = kChat, .valence = 0.9, .arousal = 0.95, .energy = 0.05, .updated_at = core::Timestamp{}};
    r.llm->mood_answer = mood_json(0.5, 0.5, -0.5);
    REQUIRE(r.run(*handler, burst()) == nullptr);

    reply_published(r);
    REQUIRE(r.memory->writes == 1);
    REQUIRE(r.memory->row.has_value());
    const auto stored = r.memory->row.value_or(core::MoodRecord{});
    REQUIRE(stored.valence == 1.0);
    REQUIRE(stored.arousal == 1.0);
    REQUIRE(stored.energy == 0.0);
    REQUIRE(r.telemetry->mood_updates.at(kHappyLabel).load() == 1);
    REQUIRE(r.telemetry->mood_updates.at(kErrorLabel).load() == 0);
}

/* Every answer outside the schema is one Warn and one error status, and the whole answer goes: it never reaches the
   engine, so no state is read and none is written, and the reply stays exactly as it was. */
TEST_CASE("brain: an answer outside the schema changes nothing and is one Warn", "[brain][mood]") {
    const auto run = [](const std::string& answer) {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->mood_answer = answer;
        REQUIRE(r.run(*handler, burst()) == nullptr);

        reply_published(r);
        REQUIRE(r.telemetry->mood_updates.at(kErrorLabel).load() == 1);
        /* The reason it did not move is the answer, not the call: the proposal was refused by the schema. */
        REQUIRE(r.telemetry->mood_proposals.at(static_cast<std::size_t>(core::MoodProposal::invalid)).load() == 1);
        /* Counted as no update of any band; the only state read is the prompt's own, before the answer arrived. */
        REQUIRE(r.telemetry->mood_loads.load() == 1);
        REQUIRE(r.memory->writes == 0);
        REQUIRE_FALSE(r.memory->row.has_value());
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: mood proposal rejected").empty());
    };
    run("not json at all");
    run(R"([{"valence_delta": 0.1}])");
    /* One key short, one key too many. */
    run(R"({"valence_delta": 0.1, "arousal_delta": 0.1})");
    run(R"({"valence_delta": 0.1, "arousal_delta": 0.1, "energy_delta": 0.1, "label": "happy"})");
    /* A string where a number belongs, and the schema's own bound, both ways. */
    run(R"({"valence_delta": "0.1", "arousal_delta": 0.1, "energy_delta": 0.1})");
    run(mood_json(1.5, 0.0, 0.0));
    run(mood_json(0.0, -1.5, 0.0));
}

/* Best-effort like the extraction: a failed call, a stop that cancelled it, and a store that refused the write are
   each one Warn, the reply is already out, and no step of any of them moves a counter as if a state had changed. */
TEST_CASE("brain: a failed, cancelled or unstored proposal never touches the reply", "[brain][mood]") {
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->mood_fail = core::ErrorCode::llm_unavailable;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        reply_published(r);
        REQUIRE(r.llm->mood_calls == 1);
        REQUIRE(r.memory->writes == 0);
        REQUIRE(r.telemetry->mood_updates.at(kErrorLabel).load() == 1);
        /* The model never answered: the call failed, and that is the reason no state moved. */
        REQUIRE(r.telemetry->mood_proposals.at(static_cast<std::size_t>(core::MoodProposal::unanswered)).load() == 1);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: mood proposal failed").empty());
    }
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        /* A stop inside the call: the handler's last tail swallows the shutdown exception, so what the runner sees
           is a completed batch, and the reply is on the bus because it went out before the call. */
        r.llm->on_mood = [&r] { r.cancel.cancel(); };
        REQUIRE(r.run(*handler, burst()) == nullptr);
        reply_published(r);
        REQUIRE(r.memory->writes == 0);
        REQUIRE(r.telemetry->mood_updates.at(kErrorLabel).load() == 1);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: mood proposal cancelled").empty());
    }
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.memory->write_fail = core::ErrorCode::memory_db_busy;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        reply_published(r);
        /* The engine logged the refusal and counted nothing, because no state moved: the counter is the handler's for
           a proposal it refused, never for a write that failed. */
        REQUIRE(r.telemetry->mood_updates.at(kErrorLabel).load() == 0);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: mood proposal not stored").empty());
    }
}

/* The two tails have one order and one input: after the reply, the facts first, then the proposal over the same
   burst — so a mood is judged from what he wrote, not from the facts tail's answer and never from the reply. */
TEST_CASE("brain: the proposal follows the facts tail on the same burst", "[brain][mood][facts]") {
    Rig r;
    auto handler = r.make_handler(core::FactsConfig{.enabled = true});
    REQUIRE(r.run(*handler, burst()) == nullptr);

    reply_published(r);
    std::scoped_lock lock(r.llm->mu);
    REQUIRE(r.llm->schemas == std::vector<cllm::ResponseSchema>{cllm::ResponseSchema::reply,
                                                                cllm::ResponseSchema::facts,
                                                                cllm::ResponseSchema::mood});
    REQUIRE(r.llm->last_mood.messages.at(2).content == "пью только зелёный чай\nи я инженер");
}

} // namespace aw::smlq_sfw::brain
