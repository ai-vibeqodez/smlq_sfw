/** @file test_facts_prompt.cpp the read side of the fact store: the floor and the limit the handler asks with, the
    fact below it stored but absent from the prompt, and a failed read answering without the section */

#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "character/reply_style.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ch = aw::smlq_sfw::core::channel;
namespace events = aw::smlq_sfw::core::events;
namespace cllm = aw::smlq_sfw::core::llm;
namespace btesting = aw::smlq_sfw::brain::testing;

namespace aw::smlq_sfw::brain {
namespace {

/* The floor the prompt reads with, and the fact that reaches it: 0.6 is the documented default. */
constexpr double kFloor = 0.6;

struct PromptTelemetry final : core::ITelemetry {
    std::atomic<int> used{0};
    void facts_used(std::size_t facts) override { used += static_cast<int>(facts); }
};

/* The store, scripted like `SqliteMemoryStore`: `rows` are the facts of the chat newest-updated first, and `facts_for`
   is where the floor and the limit are applied — the caller's numbers, never a threshold over rows it already has. */
struct FactStore final : core::IMemoryStore {
    std::vector<core::UserFact> rows;
    std::optional<core::ErrorCode> fail_with;
    std::atomic<int> reads{0};
    double asked_floor = -1.0;
    std::size_t asked_limit = 0;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> save(core::TraceId,
                                                                                         core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    attach_media_text(core::TraceId, core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_embedding(core::TraceId, core::ChatId, core::MessageId, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::SearchHit>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    context_around(core::TraceId, core::ChatId, core::MessageId, std::size_t, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
    remove_older_than(core::TraceId, core::Timestamp) override {
        co_return std::size_t{0};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    upsert_fact(core::TraceId, core::UserFact) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId trace_id, core::ChatId, double min_confidence, std::size_t limit) override {
        ++reads;
        asked_floor = min_confidence;
        asked_limit = limit;
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted read failure", trace_id});
        }
        std::vector<core::UserFact> answer;
        for (const auto& row : rows) {
            if (row.confidence < min_confidence) continue;
            if (answer.size() == limit) break;
            answer.push_back(row);
        }
        co_return answer;
    }
    /* Personality arrives with its own phase: the profile is not what this case scripts, so the surface answers the
       empty store and a save that stores nothing. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PersonalityProfile>, core::Error>>
    current_personality(core::TraceId) override {
        co_return std::optional<core::PersonalityProfile>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_personality_profile(core::TraceId, core::ProfileVersion, std::vector<core::StyleExample>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId, core::ChatId) override {
        co_return std::optional<core::MoodRecord>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_mood_state(core::TraceId, core::MoodRecord) override {
        co_return std::expected<void, core::Error>{};
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AttitudeRecord>, core::Error>>
    attitude(core::TraceId, core::ChatId) override {
        co_return std::optional<core::AttitudeRecord>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_attitude(core::TraceId, core::AttitudeRecord) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::int64_t, core::Error>>
    save_note(core::TraceId, core::ChatId, std::string) override {
        co_return std::int64_t{0};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_note_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId, core::ChatId, std::string, std::size_t) override {
        co_return std::vector<core::Note>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::NoteHit>{};
    }
    /* The web documents: not what this case scripts, so a document is "stored" and the read is empty. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<std::int64_t>, core::Error>>
    save_web_document(core::TraceId, core::web::ContentDocument, core::Timestamp) override {
        co_return std::optional<std::int64_t>{1};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId, std::size_t) override {
        co_return std::vector<core::web::ContentDocument>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<std::int64_t>, core::Error>>
    save_web_chunks(core::TraceId, std::int64_t, std::vector<std::string>) override {
        co_return std::vector<std::int64_t>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_web_chunk_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::WebChunkHit>, core::Error>>
    search_web_chunks(core::TraceId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::WebChunkHit>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::ProviderUsage>, core::Error>>
    provider_usage(core::TraceId, std::string, std::string) override {
        co_return std::optional<core::ProviderUsage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    add_provider_usage(core::TraceId, std::string, std::string, core::ProviderUsage) override {
        co_return std::expected<void, core::Error>{};
    }
};

/* The model, recording the prompt it was handed. The reply is fixed — and the mood proposal, which is not a prompt,
   is answered without being recorded: this file is about what reached the reply. */
struct PromptLlm final : cllm::ILLMClient {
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

struct Capture {
    std::mutex mu;
    std::vector<ch::SendMessageCommand> msgs;
};

struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<Capture> cap = std::make_shared<Capture>();
    std::shared_ptr<PromptTelemetry> telemetry = std::make_shared<PromptTelemetry>();
    std::shared_ptr<PromptLlm> llm = std::make_shared<PromptLlm>();
    std::shared_ptr<FactStore> memory = std::make_shared<FactStore>();
    btesting::RecordingSleep sleep;
    aw::tpl::threading::CancellationTokenSource cancel;
    aw::tobus::Subscription sub_msg;

    Rig() {
        const auto capture = cap;
        sub_msg = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendMessageCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
                std::scoped_lock lk(capture->mu);
                capture->msgs.push_back(std::move(cmd));
                co_return;
            });
    }

    /* The extraction is off in every case here: this file is the reply's prompt, and a second generation would only
       make the reply's own assertions noisier. The read is not the tail's switch — that is what these pin. */
    [[nodiscard]] std::unique_ptr<TurnHandler> make_handler() const {
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false, .extract_contacts = false, .min_confidence = kFloor}, core::UserId{},
            btesting::FakeClock{}, btesting::FixedWallClock{}));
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

core::UserFact fact(std::string key, std::string value, double confidence) {
    core::UserFact row;
    row.chat_id = 77;
    row.key = std::move(key);
    row.value = std::move(value);
    row.confidence = confidence;
    return row;
}

/* The turn the intake publishes for one accepted message (core/events/turn.hpp). */
events::TurnRequestEvent message() {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(1);
    evt.message.chat_id = 77;
    evt.message.message_id = 5;
    evt.message.text = "hello";
    return events::request_for(evt);
}

} // namespace

/* The store is asked with the configured floor and the section's own 20-fact bound, and what it answers is what the
   model is told — a fact at the floor included, a lower-confidence one left out because the store's read is the
   floor's owner. */
TEST_CASE("brain: the known facts reach the prompt at the configured floor", "[brain][facts][E2E-MEMORY-11]") {
    Rig r;
    r.memory->rows.push_back(fact("favourite_drink", "зелёный чай", 0.9));
    r.memory->rows.push_back(fact("occupation", "инженер", 0.4));
    r.memory->rows.push_back(fact("weight_kg", "78", kFloor));
    auto handler = r.make_handler();
    r.run(*handler, message());

    REQUIRE(r.memory->reads.load() == 1);
    REQUIRE(r.memory->asked_floor == kFloor);
    REQUIRE(r.memory->asked_limit == PromptBudget::facts_limit);
    REQUIRE(r.telemetry->used.load() == 2);
    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
    }
    std::scoped_lock lock(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 3); /* persona, the facts section, the message */
    const auto& section = r.llm->last_messages.at(1).content;
    REQUIRE(r.llm->last_messages.at(1).role == "system");
    REQUIRE(section.starts_with("Что я знаю о собеседнике:"));
    REQUIRE(section.contains("- favourite_drink: зелёный чай\n"));
    REQUIRE(section.contains("- weight_kg: 78\n"));
    /* Below the floor: stored, and not used in a reply. */
    REQUIRE(!section.contains("occupation"));
}

/* Best-effort by contract: a failed read is one Warn and the reply goes out from the persona and the burst alone. */
TEST_CASE("brain: a failed facts read answers without the section", "[brain][facts]") {
    btesting::LogCapture logs;
    Rig r;
    r.memory->fail_with = core::ErrorCode::storage_query_fail;
    auto handler = r.make_handler();
    r.run(*handler, message());

    REQUIRE(r.memory->reads.load() == 1);
    REQUIRE(r.telemetry->used.load() == 0);
    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    }
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: facts unavailable").empty());
    std::scoped_lock lock(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 2);
    for (const auto& m : r.llm->last_messages) {
        REQUIRE(!m.content.contains("Что я знаю о собеседнике:"));
    }
}

} // namespace aw::smlq_sfw::brain
