/** @file test_scope.cpp RULE-ACCESS-09's isolation: a prompt assembled for one chat carries no other chat's material */

#include "brain/attitude.hpp"
#include "brain/mood.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/trace_id.hpp"

#include "character/reply_style.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace ch = aw::smlq_sfw::core::channel;
namespace cllm = aw::smlq_sfw::core::llm;
namespace events = aw::smlq_sfw::core::events;
namespace btesting = aw::smlq_sfw::brain::testing;

namespace aw::smlq_sfw::brain {
namespace {

/* The turn's chat and the one beside it: the ids the two chats' rows carry, so a row that reached the wrong prompt is
   read in the prompt's own text. */
constexpr core::ChatId kChat = 77;
constexpr core::ChatId kOther = 99;

/* One stored message of a chat, as the window and the recall hold it. */
core::MemoryMessage message_of(core::ChatId chat_id, core::MessageId message_id, std::string text) {
    return core::MemoryMessage{chat_id,
                               message_id,
                               core::UserId{5151},
                               core::MessageDirection::incoming,
                               std::move(text),
                               core::Timestamp{std::chrono::seconds{1'000}},
                               "live",
                               core::MessageKind::text};
}

/* The store with two chats' material in it: every read answers the rows of the chat it was asked about, which is the
   real store's `WHERE chat_id` clause, and records the chat it was asked about — so a row of the other chat can reach
   the prompt only if a read asked for that chat, and the case proves both halves. */
struct TwoChatStore final : btesting::NullMemoryStore {
    /* The window's own rows and the older excerpt are different messages, so the two sections are read apart. */
    std::vector<core::MemoryMessage> window{message_of(kChat, 3, "наше недавнее сообщение"),
                                            message_of(kOther, 2, "чужая старая история")};
    std::vector<core::SearchHit> hits{{message_of(kChat, 1, "наша старая история"), 0.9F},
                                      {message_of(kOther, 2, "чужая старая история"), 0.9F}};
    std::vector<core::UserFact> facts;
    /* Every chat-scoped read the turn made, in order. */
    std::vector<core::ChatId> asked;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId chat_id, std::size_t limit) override {
        asked.push_back(chat_id);
        std::vector<core::MemoryMessage> rows;
        for (const auto& row : window) {
            if (rows.size() == limit) break;
            if (row.chat_id == chat_id) rows.push_back(row);
        }
        co_return rows;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId, core::ChatId chat_id, std::string, std::vector<float>, std::size_t limit) override {
        asked.push_back(chat_id);
        std::vector<core::SearchHit> found;
        for (const auto& hit : hits) {
            if (found.size() == limit) break;
            if (hit.message.chat_id == chat_id) found.push_back(hit);
        }
        co_return found;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    context_around(core::TraceId, core::ChatId chat_id, core::MessageId message_id, std::size_t, std::size_t) override {
        asked.push_back(chat_id);
        for (const auto& hit : hits)
            if (hit.message.chat_id == chat_id && hit.message.message_id == message_id)
                co_return std::vector<core::MemoryMessage>{hit.message};
        for (const auto& row : window)
            if (row.chat_id == chat_id && row.message_id == message_id) co_return std::vector<core::MemoryMessage>{row};
        co_return std::vector<core::MemoryMessage>{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId, core::ChatId chat_id, double min_confidence, std::size_t limit) override {
        asked.push_back(chat_id);
        std::vector<core::UserFact> found;
        for (const auto& fact : facts) {
            if (found.size() == limit) break;
            if (fact.chat_id == chat_id && fact.confidence >= min_confidence) found.push_back(fact);
        }
        co_return found;
    }

    /* The two state rows the engines read are chat-scoped as well, and their absence is the baseline: the case counts
       the chat they asked for, never the value. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId, core::ChatId chat_id) override {
        asked.push_back(chat_id);
        co_return std::optional<core::MoodRecord>{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AttitudeRecord>, core::Error>>
    attitude(core::TraceId, core::ChatId chat_id) override {
        asked.push_back(chat_id);
        co_return std::optional<core::AttitudeRecord>{};
    }
};

/* The model, recording the reply's prompt: the mood and standing proposals are answered without being recorded, so
   what a case reads is what the reply was handed. */
struct ScopeLlm final : cllm::ILLMClient {
    std::mutex mu;
    std::vector<cllm::ChatMessage> last_messages;

    aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        if (request.response_schema == cllm::ResponseSchema::attitude) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralAttitudeAnswer}};
        }
        if (request.response_schema == cllm::ResponseSchema::mood) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralMoodAnswer}};
        }
        {
            std::scoped_lock lock(mu);
            last_messages = request.messages;
        }
        co_return cllm::GenerateResponse{.reply = "model says hi", .tool_calls = {}, .text = {}};
    }

    aw::tpl::threading::tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest) override {
        co_return cllm::EmbeddingResponse{.model = "scripted-embed", .vector = {1.0F, 0.0F}};
    }
};

struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<core::ITelemetry> telemetry = std::make_shared<core::ITelemetry>();
    std::shared_ptr<ScopeLlm> llm = std::make_shared<ScopeLlm>();
    std::shared_ptr<TwoChatStore> memory = std::make_shared<TwoChatStore>();
    btesting::RecordingSleep sleep;
    aw::tpl::threading::CancellationTokenSource cancel;

    [[nodiscard]] std::unique_ptr<TurnHandler> handler() const {
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{}, btesting::FixedWallClock{}));
    }

    void run(TurnHandler& handler, events::TurnRequestEvent turn) const {
        aw::tpl::threading::tasks::TaskGroup group;
        aw::tpl::threading::tasks::co_spawn(
            group, handler.handle_batch(std::deque<events::TurnRequestEvent>{std::move(turn)}, cancel.token()),
            [](std::exception_ptr) {});
        group.wait();
        bus->drain().wait();
    }
};

/* The turn the intake publishes for one accepted message of the first chat. */
events::TurnRequestEvent message() {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(1);
    evt.message.chat_id = kChat;
    evt.message.message_id = 5;
    evt.message.sender_user_id = 5151;
    evt.message.text = "hello";
    return events::request_for(evt);
}

} // namespace

/* The isolation is two claims, and the case reads both: every chat-scoped read of the turn asked for its own chat, and
   the prompt that came back carries that chat's window, recall and facts — and not one word of the other chat's. */
TEST_CASE("brain: a prompt carries the turn's chat alone, and no other chat's recall or facts",
          "[brain][RULE-ACCESS-09]") {
    Rig r;
    core::UserFact mine;
    mine.chat_id = kChat;
    mine.key = "favourite_drink";
    mine.value = "зелёный чай";
    mine.confidence = 0.9;
    core::UserFact theirs;
    theirs.chat_id = kOther;
    theirs.key = "favourite_drink";
    theirs.value = "чёрный кофе";
    theirs.confidence = 0.9;
    r.memory->facts = {mine, theirs};
    auto handler = r.handler();
    r.run(*handler, message());

    /* Every read that takes a chat was asked for the turn's chat, and the two state rows included. */
    REQUIRE_FALSE(r.memory->asked.empty());
    for (const auto chat_id : r.memory->asked)
        REQUIRE(chat_id == kChat);

    std::scoped_lock lock(r.llm->mu);
    REQUIRE_FALSE(r.llm->last_messages.empty());
    std::string prompt;
    for (const auto& message : r.llm->last_messages)
        prompt += message.content + "\n";
    /* The chat's own material reached the prompt through the window, the recall section and the facts section. */
    REQUIRE(prompt.contains("наше недавнее сообщение"));
    REQUIRE(prompt.contains("наша старая история"));
    REQUIRE(prompt.contains("зелёный чай"));
    /* The other chat's words and value never did. */
    REQUIRE_FALSE(prompt.contains("чужая старая история"));
    REQUIRE_FALSE(prompt.contains("чёрный кофе"));
}

} // namespace aw::smlq_sfw::brain
