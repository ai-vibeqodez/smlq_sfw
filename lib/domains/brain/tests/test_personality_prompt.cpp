/** @file test_personality_prompt.cpp the style sections of the reply's prompt through the handler: the approved
    profile's persona and examples, the mood label that picks between them, and the mood's own guidance section */

#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "character/reply_style.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;
namespace events = aw::smlq_sfw::core::events;
namespace cllm = aw::smlq_sfw::core::llm;
namespace ch = aw::smlq_sfw::core::channel;
namespace tasks = aw::tpl::threading::tasks;
namespace btesting = aw::smlq_sfw::brain::testing;

namespace {

/* The store the reply reads: the approved profile it answers with, the mood row the prompt's label comes from, an
   empty conversation and no facts. `profile_reads` and `mood_reads` count the reads, so a generation that skipped one
   is visible. */
struct Store final : core::IMemoryStore {
    std::optional<core::PersonalityProfile> answer;
    std::optional<core::MoodRecord> mood;
    /* The mood read's error path: the engine turns it into one Warn and the baseline, which is what the reply gets. */
    bool mood_fail = false;
    std::atomic<int> profile_reads{0};
    std::atomic<int> mood_reads{0};

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save(core::TraceId, core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> attach_media_text(core::TraceId,
                                                                                  core::MemoryMessage) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_embedding(core::TraceId, core::ChatId, core::MessageId, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::SearchHit>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    context_around(core::TraceId, core::ChatId, core::MessageId, std::size_t, std::size_t) override {
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::size_t, core::Error>> remove_older_than(core::TraceId,
                                                                                         core::Timestamp) override {
        co_return std::size_t{0};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> upsert_fact(core::TraceId, core::UserFact) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId, core::ChatId, double, std::size_t) override {
        co_return std::vector<core::UserFact>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::optional<core::PersonalityProfile>, core::Error>>
    current_personality(core::TraceId) override {
        ++profile_reads;
        co_return answer;
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_personality_profile(core::TraceId, core::ProfileVersion, std::vector<core::StyleExample>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId trace_id, core::ChatId) override {
        ++mood_reads;
        if (mood_fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return mood;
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

/* The model, scripted: records the messages it was asked and answers one fixed reply — and the mood proposal, which
   is not a prompt, is answered without being recorded. */
struct Model final : cllm::ILLMClient {
    std::vector<cllm::ChatMessage> last_messages;
    std::mutex mu;

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        if (request.response_schema == cllm::ResponseSchema::attitude) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralAttitudeAnswer}};
        }
        if (request.response_schema == cllm::ResponseSchema::mood) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralMoodAnswer}};
        }
        std::scoped_lock lock(mu);
        last_messages = request.messages;
        co_return cllm::GenerateResponse{
            .reply = "ok", .tool_calls = {}, .text = {}, .prompt_tokens = 0, .completion_tokens = 0};
    }
    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest request) override {
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "no embeddings here", request.trace_id});
    }
};

struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<btesting::RecordingTelemetry> telemetry = std::make_shared<btesting::RecordingTelemetry>();
    std::shared_ptr<Store> store = std::make_shared<Store>();
    std::shared_ptr<Model> model = std::make_shared<Model>();
    /* The config's persona: what the reply falls back on while no profile is approved, and what a reload replaces. */
    std::shared_ptr<btesting::TestPromptSource> prompt =
        std::make_shared<btesting::TestPromptSource>("you are a companion");
    btesting::RecordingSleep sleep;

    [[nodiscard]] std::unique_ptr<brain::TurnHandler> make_handler() const {
        return std::make_unique<brain::TurnHandler>(std::make_shared<brain::TurnPipeline>(
            bus, telemetry, model, store, std::make_shared<brain::BudgetPromptBuilder>(),
            brain::create_personality_engine(store, telemetry), btesting::make_mood_engine(store, telemetry),
            btesting::make_attitude_engine(store, telemetry), btesting::make_activity_engine(telemetry), prompt,
            brain::ReplyStyle{false, {}}, std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{}, btesting::FixedWallClock{}));
    }

    /* One generation on this rig's token, drained: the handler runs on the calling thread, and the bus is read after
       everything it published has been delivered (nothing subscribes here, so only the drain matters). */
    void run(brain::TurnHandler& handler, events::TurnRequestEvent turn) const {
        aw::tpl::threading::CancellationTokenSource cancel;
        tasks::TaskGroup group;
        tasks::co_spawn(group,
                        handler.handle_batch(std::deque<events::TurnRequestEvent>{std::move(turn)}, cancel.token()),
                        [](std::exception_ptr) {});
        group.wait();
        bus->drain().wait();
    }
};

/* The turn the intake publishes for one accepted message (core/events/turn.hpp). */
events::TurnRequestEvent message(std::string text) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(1);
    evt.message.chat_id = 77;
    evt.message.message_id = 5;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

core::PersonalityProfile profile(std::int64_t version, std::string prompt, std::vector<std::string> examples) {
    core::PersonalityProfile value;
    value.version.version = version;
    value.version.system_prompt = std::move(prompt);
    value.examples.reserve(examples.size());
    for (auto& text : examples)
        value.examples.push_back({.text = std::move(text), .mood = {}});
    return value;
}

} // namespace

/* A store with no approved version is the ordinary first run: the prompt is llm.system_prompt and the message, with
   no style section — exactly what it was before a profile existed. */
TEST_CASE("brain: a reply with no approved profile is on llm.system_prompt", "[brain][llm][personality]") {
    Rig r;
    auto handler = r.make_handler();
    r.run(*handler, message("hello"));

    REQUIRE(r.store->profile_reads.load() == 1);
    std::scoped_lock lock(r.model->mu);
    REQUIRE(r.model->last_messages.size() == 2);
    REQUIRE(r.model->last_messages.at(0).role == "system");
    REQUIRE(r.model->last_messages.at(0).content.starts_with("you are a companion\n\nКто говорит: "));
    REQUIRE(r.model->last_messages.at(1).content == "hello");
}

/* A reload swaps `llm.system_prompt` in the app's holder, and the handler asks the source on every generation: the
   next reply is the new persona without a restart, which is the whole point of the seam crossing app into Brain. */
TEST_CASE("brain: a reloaded system prompt is what the next reply is built on", "[brain][llm][personality]") {
    Rig r;
    auto handler = r.make_handler();
    r.run(*handler, message("hello"));

    r.prompt->set("ты — новый голос");
    r.run(*handler, message("again"));

    REQUIRE(r.store->profile_reads.load() == 2);
    std::scoped_lock lock(r.model->mu);
    REQUIRE(r.model->last_messages.size() == 2);
    REQUIRE(r.model->last_messages.at(0).role == "system");
    REQUIRE(r.model->last_messages.at(0).content.starts_with("ты — новый голос\n\nКто говорит: "));
}

/* An approval that lands after the handler was built is what the next reply speaks in: the profile is read once per
   generation, never captured at construction. The persona replaces llm.system_prompt and the examples follow as one
   system section. */
TEST_CASE("brain: an approval reaches the next reply's prompt", "[brain][llm][personality]") {
    Rig r;
    auto handler = r.make_handler();
    r.run(*handler, message("hello"));

    r.store->answer = profile(3, "ты — одобренный голос", {"Пример раз.", "Пример два."});
    r.run(*handler, message("again"));

    REQUIRE(r.store->profile_reads.load() == 2);
    std::scoped_lock lock(r.model->mu);
    REQUIRE(r.model->last_messages.size() == 3); /* persona, the style examples, the current message */
    REQUIRE(r.model->last_messages.at(0).content.starts_with("ты — одобренный голос\n\n"));
    REQUIRE(r.model->last_messages.at(1).role == "system");
    REQUIRE(r.model->last_messages.at(1).content.starts_with("Так я пишу:"));
    REQUIRE(r.model->last_messages.at(1).content.contains("- Пример раз.\n"));
    REQUIRE(r.model->last_messages.at(1).content.contains("- Пример два.\n"));
    REQUIRE(r.model->last_messages.at(2).content == "again");
}

/* The label decides which approved examples fill the style section: a sad state puts the words she wrote sad first, so
   the voice anchor moves with the tone and a neutral one is anchored by whatever was approved for any mood. */
TEST_CASE("brain: a sad mood puts the sad example first in the prompt", "[brain][llm][personality][mood]") {
    Rig r;
    r.store->mood = core::MoodRecord{
        .chat_id = 77, .valence = -0.6, .arousal = 0.4, .energy = 0.4, .updated_at = core::Timestamp{}};
    core::PersonalityProfile approved = profile(2, "ты — одобренный голос", {});
    approved.examples = {
        {.text = "весёлый пример", .mood = "happy"},
        {.text = "без тега", .mood = {}},
        {.text = "грустный пример", .mood = "sad"},
    };
    r.store->answer = approved;
    auto handler = r.make_handler();
    r.run(*handler, message("hello"));

    std::scoped_lock lock(r.model->mu);
    /* persona, the style examples, the mood guidance the same state adds, the current message */
    REQUIRE(r.model->last_messages.size() == 4);
    const auto& section = r.model->last_messages.at(1).content;
    const auto sad = section.find("- грустный пример\n");
    const auto untagged = section.find("- без тега\n");
    const auto happy = section.find("- весёлый пример\n");
    REQUIRE(sad != std::string::npos);
    REQUIRE(untagged != std::string::npos);
    REQUIRE(happy != std::string::npos);
    REQUIRE(sad < untagged);
    REQUIRE(untagged < happy);
    /* One read for the prompt, and the tail's own load inside its update: the reply asks for the state once. */
    REQUIRE(r.store->mood_reads.load() == 2);
    REQUIRE(r.model->last_messages.at(2).content.starts_with("Настроение: грустное."));
    REQUIRE(r.model->last_messages.at(3).content == "hello");
}

/* The same state colours the tone as well as the example order: one guidance section naming the label, after the
   examples and before the current message. */
TEST_CASE("brain: a sad mood's guidance section reaches the model", "[brain][llm][personality][mood]") {
    Rig r;
    r.store->mood = core::MoodRecord{
        .chat_id = 77, .valence = -0.6, .arousal = 0.4, .energy = 0.4, .updated_at = core::Timestamp{}};
    r.store->answer = profile(2, "ты — одобренный голос", {"Пример раз."});
    auto handler = r.make_handler();
    r.run(*handler, message("hello"));

    std::scoped_lock lock(r.model->mu);
    /* persona, the style examples, the mood guidance, the current message */
    REQUIRE(r.model->last_messages.size() == 4);
    REQUIRE(r.model->last_messages.at(2).role == "system");
    REQUIRE(r.model->last_messages.at(2).content.starts_with("Настроение: грустное."));
    REQUIRE(r.model->last_messages.at(2).content.contains("- Говори тише, мягче и короче.\n"));
    REQUIRE(r.model->last_messages.at(3).content == "hello");
}

/* The failure the AC names is the engine's own: a state the store cannot answer is one Warn and the baseline, so the
   prompt has no section and the generation is asked all the same. Nothing about a mood fails a reply. */
TEST_CASE("brain: an unreadable mood leaves the prompt without the section", "[brain][llm][personality][mood]") {
    btesting::LogCapture logs;
    Rig r;
    r.store->mood_fail = true;
    r.store->answer = profile(2, "ты — одобренный голос", {"Пример раз."});
    auto handler = r.make_handler();
    r.run(*handler, message("hello"));

    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "mood unavailable").empty());
    std::scoped_lock lock(r.model->mu);
    REQUIRE(r.model->last_messages.size() == 3); /* persona, the style examples, the current message */
    for (const auto& asked : r.model->last_messages) {
        REQUIRE(!asked.content.contains("Настроение:"));
    }
}
