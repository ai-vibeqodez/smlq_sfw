/** @file facts_fixture.hpp The facts tail's shared test support: the recording store, the scripted extraction
    client and the rig the facts tests run on */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_FACTS_FIXTURE_HPP
#define BRAIN_TESTS_FACTS_FIXTURE_HPP

#include "brain/orchestrator.hpp"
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

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstddef>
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

namespace aw::smlq_sfw::brain::facts_testing {
namespace ch = core::channel;
namespace events = core::events;
namespace cllm = core::llm;
namespace btesting = testing;

/* The husband's id in this file, and a contact's: the handler compares the burst's sender against the configured
   one and infers nothing else. */
constexpr core::UserId kHusband = 424242;
constexpr core::UserId kContact = 777;

/* The extraction's two counters, and the hook the shutdown case needs: a stop landing just after the reply was
   published, which is the gap between the two calls. */
struct FactsTelemetry final : core::ITelemetry {
    std::atomic<int> written{0};
    std::atomic<int> rejected{0};
    std::function<void()> on_processing;
    void observe_processing(std::chrono::duration<double>) override {
        if (on_processing) on_processing();
    }
    void facts_written() override { ++written; }
    void facts_rejected() override { ++rejected; }
};

/* The store, recording what the tail wrote and scripting the read of the facts already known. `recent`/`similar` and
   the other read surfaces answer empty: this file is about the two facts calls, not the prompt's history. */
struct RecordingStore final : core::IMemoryStore {
    std::mutex mu;
    std::vector<core::UserFact> facts;
    std::vector<core::UserFact> existing;
    std::optional<core::ErrorCode> fail_with;
    std::optional<core::ErrorCode> fail_read_with;
    std::atomic<int> reads{0};
    double asked_floor = -1.0;
    std::size_t asked_limit = 0;
    core::ChatId asked_chat{};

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
    upsert_fact(core::TraceId trace_id, core::UserFact fact) override {
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted store refusal", trace_id});
        }
        std::scoped_lock lock(mu);
        facts.push_back(std::move(fact));
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId trace_id, core::ChatId chat_id, double min_confidence, std::size_t limit) override {
        ++reads;
        asked_floor = min_confidence;
        asked_limit = limit;
        asked_chat = chat_id;
        if (fail_read_with) {
            co_return std::unexpected(core::Error{*fail_read_with, "scripted read refusal", trace_id});
        }
        std::vector<core::UserFact> answer;
        for (const auto& row : existing) {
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

/* The model, scripted per schema: a reply to the reply request, `answer` to the extraction — which is also the place
   the request's schema and bound are recorded — and the neutral answer to the mood proposal, which this file does not
   script. A cancelled token throws the way `LlamaClient` does, so the shutdown case runs the real path. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::atomic<int> reply_calls{0};
    std::atomic<int> extract_calls{0};
    std::atomic<int> mood_calls{0};
    std::mutex mu;
    cllm::GenerateRequest last_extraction;
    std::string answer = R"({"facts": []})";
    std::optional<core::ErrorCode> fail_with;

    aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override {
        if (request.response_schema == cllm::ResponseSchema::attitude) {
            co_return cllm::GenerateResponse{.reply = {},
                                             .tool_calls = {},
                                             .text = std::string{btesting::kNeutralAttitudeAnswer},
                                             .prompt_tokens = 0};
        }
        if (request.response_schema == cllm::ResponseSchema::mood) {
            ++mood_calls;
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralMoodAnswer}, .prompt_tokens = 0};
        }
        if (request.response_schema == cllm::ResponseSchema::facts) {
            ++extract_calls;
            {
                std::scoped_lock lock(mu);
                last_extraction = request;
            }
            if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
            if (fail_with) co_return std::unexpected(core::Error{*fail_with, "scripted failure", request.trace_id});
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = answer, .prompt_tokens = 9, .completion_tokens = 3};
        }
        ++reply_calls;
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
    std::shared_ptr<FactsTelemetry> telemetry = std::make_shared<FactsTelemetry>();
    std::shared_ptr<ScriptedLlm> llm = std::make_shared<ScriptedLlm>();
    std::shared_ptr<RecordingStore> memory = std::make_shared<RecordingStore>();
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

    [[nodiscard]] std::unique_ptr<TurnHandler> make_handler(core::FactsConfig facts = {},
                                                            core::UserId husband = kHusband) const {
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep, facts, husband,
            btesting::FakeClock{}, btesting::FixedWallClock{}));
    }

    /* The handler, run to completion on this rig's token: a reply and its tail, or the exception the runner would
       catch. The published commands are drained afterwards, so a test reads the bus once everything ran. */
    std::exception_ptr run(TurnHandler& handler, std::deque<events::TurnRequestEvent> batch) const {
        aw::tpl::threading::tasks::TaskGroup group;
        std::exception_ptr failure;
        aw::tpl::threading::tasks::co_spawn(group, handler.handle_batch(std::move(batch), cancel.token()),
                                            [&failure](std::exception_ptr ep) { failure = ep; });
        group.wait();
        bus->drain().wait();
        return failure;
    }
};

/* One accepted-shape fact with a key and a value of any length, for the bounds: written through the library rather
   than by hand, so an over-long key is over-long in the bytes the parser sees. */
inline std::string fact_json(std::string key, std::string value) {
    return nlohmann::json{{"facts", nlohmann::json::array({nlohmann::json{
                                        {"key", std::move(key)}, {"value", std::move(value)}, {"confidence", 0.5}}})}}
        .dump();
}

/* The turn the intake publishes for one accepted message: the same translation, so the rig speaks the bus's own
   shape. */
inline events::TurnRequestEvent message(core::MessageId message_id, std::string text, core::UserId sender = kHusband) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(message_id));
    evt.message.chat_id = 77;
    evt.message.message_id = message_id;
    evt.message.sender_user_id = sender;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

inline std::deque<events::TurnRequestEvent> burst() {
    return std::deque<events::TurnRequestEvent>{message(1, "пью только зелёный чай"), message(2, "и я инженер")};
}

/* One fact the store already holds, in the order `facts_for` answers it (newest-updated first). */
inline core::UserFact known_fact(std::string key, std::string value, double confidence = 0.5) {
    core::UserFact fact;
    fact.chat_id = 77;
    fact.key = std::move(key);
    fact.value = std::move(value);
    fact.confidence = confidence;
    return fact;
}

} // namespace aw::smlq_sfw::brain::facts_testing

#endif // BRAIN_TESTS_FACTS_FIXTURE_HPP
