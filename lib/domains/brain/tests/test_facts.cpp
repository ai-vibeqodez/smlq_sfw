/** @file test_facts.cpp the facts tail: the schema call after the published reply, the store write, the contact
    exclusion, every refused answer and the shutdown path */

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

namespace ch = aw::smlq_sfw::core::channel;
namespace events = aw::smlq_sfw::core::events;
namespace cllm = aw::smlq_sfw::core::llm;
namespace btesting = aw::smlq_sfw::brain::testing;

namespace aw::smlq_sfw::brain {
namespace {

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

/* The store, recording what the tail wrote. The read surface answers empty: this file is about the write. */
struct RecordingStore final : core::IMemoryStore {
    std::mutex mu;
    std::vector<core::UserFact> facts;
    std::optional<core::ErrorCode> fail_with;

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
    facts_for(core::TraceId, core::ChatId, double, std::size_t) override {
        co_return std::vector<core::UserFact>{};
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
std::string fact_json(std::string key, std::string value) {
    return nlohmann::json{{"facts", nlohmann::json::array({nlohmann::json{
                                        {"key", std::move(key)}, {"value", std::move(value)}, {"confidence", 0.5}}})}}
        .dump();
}

/* The turn the intake publishes for one accepted message: the same translation, so the rig speaks the bus's own
   shape. */
events::TurnRequestEvent message(core::MessageId message_id, std::string text, core::UserId sender = kHusband) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(message_id));
    evt.message.chat_id = 77;
    evt.message.message_id = message_id;
    evt.message.sender_user_id = sender;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

std::deque<events::TurnRequestEvent> burst() {
    return std::deque<events::TurnRequestEvent>{message(1, "пью только зелёный чай"), message(2, "и я инженер")};
}

} // namespace

/* The reply is on the bus before the extraction is asked: the tail must cost the reply nothing, and the two are two
   calls with two schemas. */
TEST_CASE("brain: a reply is followed by one bounded extraction that stores what it accepted", "[brain][facts]") {
    Rig r;
    auto handler = r.make_handler();
    r.llm->answer = R"({"facts": [
        {"key": "favourite_drink", "value": "зелёный чай", "confidence": 0.8},
        {"key": "occupation", "value": "инженер", "confidence": 0.5}
    ]})";
    REQUIRE(r.run(*handler, burst()) == nullptr);

    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        REQUIRE(r.cap->msgs.at(0).message.reply_to_message_id == 2);
    }
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.llm->extract_calls.load() == 1);

    std::scoped_lock lock(r.llm->mu);
    const auto& request = r.llm->last_extraction;
    REQUIRE(request.response_schema == cllm::ResponseSchema::facts);
    /* The plan's bound: ten seconds and at most one retry. */
    REQUIRE(request.bound.has_value());
    /* Copied out first: the extraction's numbers, checked after the presence of the bound they live in. */
    const auto bound = request.bound.value_or(cllm::GenerateBound{});
    REQUIRE(bound.timeout == std::chrono::milliseconds{10'000});
    REQUIRE(bound.retries == 1);
    /* The burst it already had, as he wrote it — not a store read and not the reply. */
    REQUIRE(request.messages.size() == 2);
    REQUIRE(request.messages.at(0).role == "system");
    REQUIRE(request.messages.at(1).role == "user");
    REQUIRE(request.messages.at(1).content == "пью только зелёный чай\nи я инженер");

    std::scoped_lock store_lock(r.memory->mu);
    REQUIRE(r.memory->facts.size() == 2);
    const auto& drink = r.memory->facts.at(0);
    REQUIRE(drink.chat_id == 77);
    REQUIRE(drink.key == "favourite_drink");
    REQUIRE(drink.value == "зелёный чай");
    REQUIRE(drink.confidence == 0.8);
    /* The message a fact was extracted from: the burst's last one. */
    REQUIRE(drink.source_message_id == core::MessageId{2});
    REQUIRE(r.memory->facts.at(1).key == "occupation");
    REQUIRE(r.telemetry->written.load() == 2);
    REQUIRE(r.telemetry->rejected.load() == 0);
}

/* A contact's chat is not his memory: the tail is skipped unless the option names them, and then it runs. */
TEST_CASE("brain: a contact's chat produces no facts unless facts.extract_contacts is set",
          "[brain][facts][RULE-MEMORY-06][E2E-MEMORY-10]") {
    {
        Rig r;
        auto handler = r.make_handler(core::FactsConfig{.enabled = true, .extract_contacts = false});
        REQUIRE(r.run(*handler, {message(1, "я люблю кофе", kContact)}) == nullptr);
        REQUIRE(r.llm->extract_calls.load() == 0);
        std::scoped_lock lock(r.memory->mu);
        REQUIRE(r.memory->facts.empty());
    }
    {
        Rig r; /* the explicit opt-in: the same message now feeds the store */
        auto handler = r.make_handler(core::FactsConfig{.enabled = true, .extract_contacts = true});
        r.llm->answer = R"({"facts": [{"key": "favourite_drink", "value": "кофе", "confidence": 0.9}]})";
        REQUIRE(r.run(*handler, {message(1, "я люблю кофе", kContact)}) == nullptr);
        REQUIRE(r.llm->extract_calls.load() == 1);
        std::scoped_lock lock(r.memory->mu);
        REQUIRE(r.memory->facts.size() == 1);
        REQUIRE(r.telemetry->written.load() == 1);
    }
}

/* Every answer outside the schema is one Warn and one rejection, and the whole answer goes: the reply was published
   before any of it and stays exactly as it was. */
TEST_CASE("brain: a malformed or out-of-range extraction is one Warn and one rejection",
          "[brain][facts][RULE-MEMORY-06]") {
    const auto run = [](const std::string& answer) {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->answer = answer;
        REQUIRE(r.run(*handler, burst()) == nullptr);

        {
            std::scoped_lock lk(r.cap->mu);
            REQUIRE(r.cap->msgs.size() == 1);
            REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        }
        REQUIRE(r.telemetry->rejected.load() == 1);
        REQUIRE(r.telemetry->written.load() == 0);
        std::scoped_lock lock(r.memory->mu);
        REQUIRE(r.memory->facts.empty());
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: facts rejected").empty());
    };
    run("not json at all");
    run(R"({"violations": []})");
    run(R"({"facts": {"key": "a"}})");
    /* No fourth fact. */
    run(R"({"facts": [
        {"key": "a", "value": "1", "confidence": 0.5}, {"key": "b", "value": "2", "confidence": 0.5},
        {"key": "c", "value": "3", "confidence": 0.5}, {"key": "d", "value": "4", "confidence": 0.5}
    ]})");
    /* A confidence outside 0..1, both ways. */
    run(R"({"facts": [{"key": "a", "value": "1", "confidence": 1.5}]})");
    run(R"({"facts": [{"key": "a", "value": "1", "confidence": -0.1}]})");
    /* An unknown key inside a fact, an over-long key and an over-long value. */
    run(R"({"facts": [{"key": "a", "value": "1", "confidence": 0.5, "source": "x"}]})");
    run(fact_json(std::string(65, 'k'), "1"));
    run(fact_json("a", std::string(513, 'v')));
}

/* The tail is best-effort like recall: a failed call or a store refusal is one Warn, never a second loop, and the
   store's own `fact_confidence_invalid` is the store's to report — the handler does not re-implement it. */
TEST_CASE("brain: a failed extraction or a refused store write never touches the reply", "[brain][facts]") {
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->fail_with = core::ErrorCode::llm_unavailable;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        REQUIRE(r.telemetry->rejected.load() == 1);
        REQUIRE(r.llm->extract_calls.load() == 1);
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: fact extraction failed").empty());
    }
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->answer = R"({"facts": [{"key": "favourite_drink", "value": "чай", "confidence": 0.8}]})";
        r.memory->fail_with = core::ErrorCode::fact_confidence_invalid;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        /* The store logged and counted it; the tail reports the refusal once and writes no counter of its own. */
        REQUIRE(r.telemetry->written.load() == 0);
        REQUIRE(r.telemetry->rejected.load() == 0);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: fact not stored").empty());
    }
}

/* Two off switches and one shutdown: `facts.enabled` false makes no extra call at all, and a stop that lands between
   the publish and the extraction cancels it through the client's own cancellation path. */
TEST_CASE("brain: the facts tail is off when the option says so, and a stop cancels it", "[brain][facts]") {
    {
        Rig r;
        auto handler = r.make_handler(core::FactsConfig{.enabled = false, .extract_contacts = true});
        REQUIRE(r.run(*handler, burst()) == nullptr);
        REQUIRE(r.llm->reply_calls.load() == 1);
        REQUIRE(r.llm->extract_calls.load() == 0);
        REQUIRE(r.telemetry->rejected.load() == 0);
    }
    {
        Rig r;
        auto handler = r.make_handler();
        r.telemetry->on_processing = [&r] { r.cancel.cancel(); };
        auto failure = r.run(*handler, burst());
        /* The reply went out; the tail was cancelled and the runner sees the ordinary shutdown exception. */
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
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
        std::scoped_lock store_lock(r.memory->mu);
        REQUIRE(r.memory->facts.empty());
    }
}

} // namespace aw::smlq_sfw::brain
