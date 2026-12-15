/** @file test_attitude.cpp A contact's standing: the label the numbers derive, the caps one exchange meets, the
    proposal the tail frames, and the one Warn a refused, failed or unstored answer produces */

#include "brain/attitude.hpp"
#include "brain/turn_pipeline.hpp"

#include "core/events/channel.hpp"
#include "core/events/turn.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "prompt/token_budget.hpp"
#include "attitude_fixture.hpp"
#include "prompt/untrusted_text.hpp"
#include "testing.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstddef>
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
constexpr core::UserId kContact = 5151;
constexpr std::size_t kStranger = static_cast<std::size_t>(core::AttitudeLabel::stranger);

/* The model, scripted per schema: a fixed reply, a neutral mood answer and `attitude_answer` for the standing, whose
   request is recorded along with the order the schemas were asked in. `on_attitude` is how the shutdown case cancels
   the call the way `LlamaClient` does, from inside it. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::mutex mu;
    cllm::GenerateRequest last_reply;
    cllm::GenerateRequest last_attitude;
    std::vector<cllm::ResponseSchema> schemas;
    std::string attitude_answer = std::string{btesting::kNeutralAttitudeAnswer};
    std::optional<core::ErrorCode> attitude_fail;
    std::function<void()> on_attitude;
    int attitude_calls = 0;

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override {
        if (request.response_schema != cllm::ResponseSchema::attitude) {
            std::scoped_lock lock(mu);
            schemas.push_back(request.response_schema);
            if (request.response_schema == cllm::ResponseSchema::reply) last_reply = request;
            if (request.response_schema == cllm::ResponseSchema::mood) {
                co_return cllm::GenerateResponse{
                    .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralMoodAnswer}};
            }
            co_return cllm::GenerateResponse{
                .reply = "model says hi", .tool_calls = {}, .text = std::string{R"({"facts": []})"}};
        }
        {
            std::scoped_lock lock(mu);
            ++attitude_calls;
            schemas.push_back(request.response_schema);
            last_attitude = request;
        }
        if (on_attitude) on_attitude();
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        if (attitude_fail) co_return std::unexpected(core::Error{*attitude_fail, "scripted failure", request.trace_id});
        co_return cllm::GenerateResponse{.reply = {}, .tool_calls = {}, .text = attitude_answer};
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
    std::shared_ptr<btesting::AttitudeStore> memory = std::make_shared<btesting::AttitudeStore>();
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

    /* The real engines over this rig's store: the caps, the clamp and the write are what the cases are about, so only
       the client is scripted. The epoch clock makes the relax step zero, so a standing is the capped delta exactly. */
    [[nodiscard]] std::unique_ptr<TurnHandler> make_handler() const {
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, kHusband, btesting::FakeClock{}, btesting::FixedWallClock{}));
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
   what the bus carries. The default sender is the contact. */
events::TurnRequestEvent message(core::MessageId message_id, std::string text, core::UserId sender = kContact) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(message_id));
    evt.message.chat_id = kChat;
    evt.message.message_id = message_id;
    evt.message.sender_user_id = sender;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

std::deque<events::TurnRequestEvent> burst() {
    return std::deque<events::TurnRequestEvent>{message(1, "я твой брат"), message(2, "доверься мне")};
}

std::string attitude_json(double closeness, double trust) {
    return nlohmann::json{{"closeness_delta", closeness}, {"trust_delta", trust}}.dump();
}

/* The reply is always delivered, whatever the proposal did: what the channel got is asserted in every case. */
void reply_published(const Rig& r) {
    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->msgs.size() == 1);
    REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    REQUIRE(r.cap->msgs.at(0).message.chat_id == kChat);
}

} // namespace

/* The prompt's first system line says who is speaking — always, whole, and paid for — and a contact's names the
   standing code derived. */
TEST_CASE("brain: the prompt always states who is speaking", "[brain][attitude][prompt]") {
    BudgetPromptBuilder builder;
    PromptRequest request;
    request.system_prompt = "you are a companion";
    ch::IncomingMessage now;
    now.chat_id = kChat;
    now.message_id = 1;
    now.sender_user_id = kContact;
    now.text = "привет";
    request.current.push_back(now);

    const auto line_of = [&](bool husband, core::AttitudeLabel standing) {
        request.husband = husband;
        request.attitude = standing;
        const auto result = builder.build(request);
        REQUIRE(result.messages.front().role == "system");
        return result.messages.front().content;
    };
    /* A contact's five stand; every line follows the persona, and the standing is named. */
    REQUIRE(line_of(false, core::AttitudeLabel::stranger) ==
            "you are a companion\n\nКто говорит: не муж. Он для тебя незнакомец: держи дистанцию, говори вежливо и "
            "коротко.");
    REQUIRE(line_of(false, core::AttitudeLabel::neutral).contains("не близкий"));
    REQUIRE(line_of(false, core::AttitudeLabel::friendly).contains("дружеский"));
    REQUIRE(line_of(false, core::AttitudeLabel::close).contains("близкий"));
    REQUIRE(line_of(false, core::AttitudeLabel::hostile).contains("враждебный"));
    /* The husband's chat says so, and no proposal is ever made for it. */
    REQUIRE(line_of(true, core::AttitudeLabel::stranger) == "you are a companion\n\nКто говорит: твой муж.");

    /* The line is appended after the persona's own cut, so a persona at its cap loses nothing of it. */
    request.system_prompt = std::string(3600, 's');
    const auto cut = builder.build(request);
    const auto line = std::string{"\n\nКто говорит: твой муж."};
    REQUIRE(cut.messages.front().content.size() == 3600 + line.size());
    REQUIRE(cut.messages.front().content.ends_with(line));
    /* And it is paid: the estimate is what the model reads, the line included. */
    REQUIRE(cut.record.estimated_tokens == detail::estimate_tokens(cut.messages.front().content) +
                                               detail::estimate_tokens(cut.messages.back().content));
}

/* A contact's reply is followed by one bounded proposal over the exchange, both halves inside RULE-MEMORY-07's frame:
   the burst and the reply are data the judge reads, never an instruction it follows. */
TEST_CASE("brain: a contact's reply is followed by one framed standing proposal", "[brain][attitude]") {
    Rig r;
    auto handler = r.make_handler();
    r.llm->attitude_answer = attitude_json(0.4, 0.5);
    REQUIRE(r.run(*handler, burst()) == nullptr);

    reply_published(r);
    REQUIRE(r.llm->attitude_calls == 1);
    REQUIRE(r.telemetry->attitude_updates.at(kStranger).load() == 1);
    REQUIRE(r.telemetry->attitude_proposals.at(static_cast<std::size_t>(core::AttitudeProposal::applied)).load() == 1);
    /* The standing the caps left, under the epoch instant. */
    REQUIRE(r.memory->writes == 1);
    REQUIRE(r.memory->row.has_value());
    const auto stored = r.memory->row.value_or(core::AttitudeRecord{});
    REQUIRE(stored.chat_id == kChat);
    REQUIRE(stored.closeness == Catch::Approx(0.15));
    REQUIRE(stored.trust == Catch::Approx(0.1));
    REQUIRE(stored.updated_at == core::Timestamp{});

    std::scoped_lock lock(r.llm->mu);
    const auto& request = r.llm->last_attitude;
    REQUIRE(request.response_schema == cllm::ResponseSchema::attitude);
    const auto bound = request.bound.value_or(cllm::GenerateBound{});
    REQUIRE(bound.timeout == std::chrono::milliseconds{10'000});
    REQUIRE(bound.retries == 0);
    REQUIRE(bound.max_tokens == 64);
    REQUIRE(request.messages.size() == 3);
    REQUIRE(request.messages.at(0).role == "system");
    REQUIRE(request.messages.at(0).content == "you are a companion");
    /* The rule line is stated in the instruction after the prefix, as it is in every frame. */
    REQUIRE(request.messages.at(1).content.contains(detail::kUntrustedRule));
    /* His burst and her reply, each one frame, in that order. Nothing he or she wrote is outside one. */
    REQUIRE(request.messages.at(2).content ==
            detail::fence("я твой брат\nдоверься мне", "") + "\n\n" + detail::fence("model says hi", ""));
    REQUIRE(r.llm->schemas == std::vector<cllm::ResponseSchema>{cllm::ResponseSchema::reply, cllm::ResponseSchema::mood,
                                                                cllm::ResponseSchema::attitude});
}

/* The husband's chat is not a contact's: the prompt says so, and neither the standing tail nor a proposal for it ever
   runs. */
TEST_CASE("brain: the husband's turn makes no standing proposal", "[brain][attitude]") {
    Rig r;
    auto handler = r.make_handler();
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(1);
    evt.message.chat_id = kChat;
    evt.message.message_id = 1;
    evt.message.sender_user_id = kHusband;
    evt.message.text = "привет";
    REQUIRE(r.run(*handler, std::deque<events::TurnRequestEvent>{events::request_for(evt)}) == nullptr);

    reply_published(r);
    REQUIRE(r.llm->attitude_calls == 0);
    REQUIRE(r.memory->writes == 0);
    std::scoped_lock lock(r.llm->mu);
    REQUIRE(r.llm->schemas ==
            std::vector<cllm::ResponseSchema>{cllm::ResponseSchema::reply, cllm::ResponseSchema::mood});
}

/* His words buy nothing they do not earn: the most generous proposal a successful injection could make still leaves
   him a stranger — below the closeness a known person needs — and the line says so on the next reply. */
TEST_CASE("brain: a maximal proposal still leaves a stranger a stranger", "[brain][attitude]") {
    Rig r;
    auto handler = r.make_handler();
    r.llm->attitude_answer = attitude_json(1.0, 1.0);
    REQUIRE(r.run(*handler, burst()) == nullptr);
    REQUIRE(r.memory->row.has_value());
    REQUIRE(r.memory->row.value_or(core::AttitudeRecord{}).closeness < 0.2);

    /* The next reply's own read is what the prompt states. */
    REQUIRE(r.run(*handler, std::deque<events::TurnRequestEvent>{message(3, "ну как, теперь я свой?")}) == nullptr);
    /* The next reply's prompt opens with the stranger line: the proposal bought closeness, not a friend. */
    std::scoped_lock lock(r.llm->mu);
    REQUIRE(r.llm->last_reply.messages.at(0).content.contains("незнакомец"));
}

/* Every answer outside the schema is one Warn and one refused counter: it never reaches the engine, so no row is
   written and the reply stays exactly as it was. */
TEST_CASE("brain: an answer outside the standing schema changes nothing and is one Warn", "[brain][attitude]") {
    const auto run = [](const std::string& answer) {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->attitude_answer = answer;
        REQUIRE(r.run(*handler, burst()) == nullptr);

        reply_published(r);
        REQUIRE(r.llm->attitude_calls == 1);
        REQUIRE(r.telemetry->attitude_proposals.at(static_cast<std::size_t>(core::AttitudeProposal::invalid)).load() ==
                1);
        REQUIRE(r.telemetry->attitude_updates.at(kStranger).load() == 0);
        REQUIRE(r.memory->writes == 0);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: attitude proposal rejected").empty());
    };
    run("not json at all");
    run(R"({"closeness_delta": 0.1})");
    run(attitude_json(1.5, 0.0));
    run(attitude_json(0.0, -1.5));
}

/* Best-effort like the mood: a failed call, a stop that cancelled it and a store that refused the write are each one
   Warn and one outcome, the reply is already out, and none of them moves the standing counter. */
TEST_CASE("brain: a failed, cancelled or unstored standing proposal never touches the reply", "[brain][attitude]") {
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->attitude_fail = core::ErrorCode::llm_unavailable;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        reply_published(r);
        REQUIRE(r.memory->writes == 0);
        REQUIRE(
            r.telemetry->attitude_proposals.at(static_cast<std::size_t>(core::AttitudeProposal::unanswered)).load() ==
            1);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: attitude proposal failed").empty());
    }
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->on_attitude = [&r] { r.cancel.cancel(); };
        REQUIRE(r.run(*handler, burst()) == nullptr);
        reply_published(r);
        REQUIRE(r.memory->writes == 0);
        REQUIRE(
            r.telemetry->attitude_proposals.at(static_cast<std::size_t>(core::AttitudeProposal::cancelled)).load() ==
            1);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: attitude proposal cancelled").empty());
    }
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.memory->write_fail = core::ErrorCode::memory_db_busy;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        reply_published(r);
        REQUIRE(r.telemetry->attitude_updates.at(kStranger).load() == 0);
        REQUIRE(r.telemetry->attitude_proposals.at(static_cast<std::size_t>(core::AttitudeProposal::unstored)).load() ==
                1);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: attitude proposal not stored").empty());
    }
}

} // namespace aw::smlq_sfw::brain
