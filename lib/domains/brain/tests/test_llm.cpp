/** @file test_llm.cpp the reply path: trace and reply_to after typing, the prompt, the pause, the fallback */

#include "brain/orchestrator.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "handlers/echo_handler.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <future>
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

struct CountingTelemetry final : core::ITelemetry {
    std::atomic<int> observed{0};
    std::atomic<int> llm_requests{0};
    std::atomic<int> generations{0};
    std::atomic<int> embeddings{0};
    std::atomic<int> searches{0};
    std::atomic<int> search_hits{-1};
    /* Meaningful only next to the call count: the value is what proves the handler reported. */
    std::atomic<core::LlmStatus> last_llm_status{core::LlmStatus::ok};
    std::atomic<core::EmbeddingStatus> last_embedding_status{core::EmbeddingStatus::ok};
    std::promise<void> completed;
    void observe_processing(std::chrono::duration<double>) override {
        ++observed;
        completed.set_value();
    }
    void llm_request(core::LlmStatus status) override {
        ++llm_requests;
        last_llm_status = status;
    }
    void observe_llm_generation(std::chrono::duration<double>) override { ++generations; }
    void embedding_request(core::EmbeddingStatus status) override {
        ++embeddings;
        last_embedding_status = status;
    }
    void observe_memory_search(std::chrono::duration<double>) override { ++searches; }
    void memory_search_hits(std::size_t hits) override { search_hits = static_cast<int>(hits); }
};

/* The store, scripted: the handler only reads, so `history` is what it answers with. `fail` is the store's error
   path, which the handler must survive. */
struct FakeMemoryStore final : btesting::NullMemoryStore {
    std::vector<core::MemoryMessage> history;
    std::vector<core::SearchHit> hits;
    bool fail = false;
    bool search_fail = false;
    std::atomic<int> reads{0};
    std::atomic<int> searches{0};

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId trace_id, core::ChatId, std::size_t) override {
        ++reads;
        if (fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return history;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId trace_id, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        ++searches;
        if (search_fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return hits;
    }
};

/* The model, scripted: records what the reply asked and answers with a fixed reply or a fixed error, and answers the
   mood proposal with the neutral delta without recording it. The answer is ready at once, so the only real-time
   element left in the graph is the presence pause, which the rig fakes. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::atomic<int> reply_calls{0};
    std::atomic<int> mood_calls{0};
    std::atomic<int> embed_calls{0};
    std::vector<cllm::ChatMessage> last_messages;
    std::vector<std::string> embedded;
    std::string last_trace;
    std::mutex mu;
    std::optional<core::ErrorCode> fail_with;
    std::optional<core::ErrorCode> embed_fail_with;

    aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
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
        ++reply_calls;
        std::scoped_lock lock(mu);
        last_messages = request.messages;
        last_trace = request.trace_id;
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted failure", request.trace_id});
        }
        co_return cllm::GenerateResponse{
            .reply = "model says hi", .tool_calls = {}, .text = {}, .prompt_tokens = 5, .completion_tokens = 2};
    }
    aw::tpl::threading::tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest request) override {
        ++embed_calls;
        std::scoped_lock lock(mu);
        embedded.push_back(request.input);
        if (embed_fail_with) {
            co_return std::unexpected(core::Error{*embed_fail_with, "scripted failure", request.trace_id});
        }
        co_return cllm::EmbeddingResponse{.model = "scripted-embed", .vector = {1.0F, 0.0F}};
    }
};

struct Capture {
    std::mutex mu;
    std::vector<ch::SendMessageCommand> msgs;
    std::vector<ch::SendTypingCommand> typing;
};

struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<Capture> cap = std::make_shared<Capture>();
    std::shared_ptr<CountingTelemetry> telemetry = std::make_shared<CountingTelemetry>();
    std::shared_ptr<ScriptedLlm> llm = std::make_shared<ScriptedLlm>();
    std::shared_ptr<FakeMemoryStore> memory = std::make_shared<FakeMemoryStore>();
    /* The persona the reply reads, replaceable between generations — what a reload does to the app's holder. */
    std::shared_ptr<btesting::TestPromptSource> prompt_source =
        std::make_shared<btesting::TestPromptSource>("companion");
    btesting::RecordingSleep sleep;
    aw::tobus::Subscription sub_msg;
    aw::tobus::Subscription sub_typing;

    Rig() {
        const auto capture = cap;
        sub_msg = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendMessageCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
                std::scoped_lock lk(capture->mu);
                capture->msgs.push_back(std::move(cmd));
                co_return;
            });
        sub_typing = bus->subscribe<ch::SendTypingCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendTypingCommand cmd) -> aw::tpl::threading::tasks::Task<void> {
                std::scoped_lock lk(capture->mu);
                capture->typing.push_back(std::move(cmd));
                co_return;
            });
    }

    [[nodiscard]] std::unique_ptr<TurnHandler> make_handler(std::chrono::milliseconds delay = {}) const {
        /* The reply path only: the facts tail has its own test_facts.cpp, so no second generation or store write
           here can make a reply assertion flaky. */
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry), prompt_source,
            ReplyStyle{false, {}}, std::make_shared<btesting::FixedDelay>(delay), sleep,
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{}, btesting::FixedWallClock{}));
    }

    [[nodiscard]] std::unique_ptr<Orchestrator> make_brain(std::chrono::milliseconds delay = {}) const {
        auto orchestrator = std::make_unique<Orchestrator>(bus, telemetry);
        orchestrator->add_handler<events::TurnRequestEvent>(make_handler(delay));
        return orchestrator;
    }

    void publish_and_settle(Orchestrator& brain, events::TurnRequestEvent evt) const {
        auto completed = telemetry->completed.get_future();
        bus->publish(std::move(evt));
        REQUIRE(completed.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
        brain.stop();
    }
};

/* The one trace every ping carries, from the source the convention names — not a hand-built string. */
core::TraceId ping_trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

/* The turn the intake publishes for one accepted message: the same translation, so the rig drives the handler with
   what the bus carries. */
events::TurnRequestEvent turn_for(ch::MessageReceivedEvent evt) {
    return events::request_for(evt);
}

events::TurnRequestEvent ping() {
    ch::MessageReceivedEvent evt;
    evt.trace_id = ping_trace();
    evt.message.chat_id = 77;
    evt.message.message_id = 5;
    evt.message.text = "hello";
    return turn_for(std::move(evt));
}

events::TurnRequestEvent event(std::int64_t message_id, std::string text) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(message_id));
    evt.message.chat_id = 77;
    evt.message.message_id = message_id;
    evt.message.text = std::move(text);
    return turn_for(std::move(evt));
}

core::MemoryMessage stored(core::MessageId message_id, std::string text, core::MessageDirection direction) {
    core::MemoryMessage message;
    message.chat_id = 77;
    message.message_id = message_id;
    message.sender_user_id = direction == core::MessageDirection::outgoing ? 1 : 11;
    message.direction = direction;
    message.text = std::move(text);
    return message;
}

} // namespace

TEST_CASE("brain: llm reply carries the trace, the chat and reply_to, after the typing indicator", "[brain][llm]") {
    Rig r;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->typing.size() == 1);
    REQUIRE(r.cap->typing.at(0).chat_id == 77);
    REQUIRE(r.cap->msgs.size() == 1);
    REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    REQUIRE(r.cap->msgs.at(0).message.chat_id == 77);
    REQUIRE(r.cap->msgs.at(0).message.reply_to_message_id == 5);
    REQUIRE(r.cap->msgs.at(0).trace_id == ping_trace());
    REQUIRE(r.telemetry->observed == 1);
    REQUIRE(r.telemetry->llm_requests == 1);
    REQUIRE(r.telemetry->last_llm_status.load() == core::LlmStatus::ok);
    REQUIRE(r.telemetry->generations == 1);
}

/* The prompt is the system text the composition root chose, then the husband's message — nothing else: no
   context, because nothing stores a conversation until Beta 1. The trace crosses the LLM seam unchanged. */
TEST_CASE("brain: the model is asked with the system prompt and the message, under the message's trace",
          "[brain][llm]") {
    Rig r;
    r.prompt_source->set("you are SmlqSfw");
    auto brain = r.make_brain(std::chrono::milliseconds{0});
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock lk(r.llm->mu);
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.llm->last_trace == ping_trace());
    REQUIRE(r.llm->last_messages.size() == 2);
    REQUIRE(r.llm->last_messages.at(0).role == "system");
    REQUIRE(r.llm->last_messages.at(0).content.starts_with("you are SmlqSfw\n\nКто говорит: "));
    REQUIRE(r.llm->last_messages.at(1).role == "user");
    REQUIRE(r.llm->last_messages.at(1).content == "hello");
}

/* The Alpha 1 presence pause survives the model: the delay the policy picks is slept before the model is asked,
   and the typing indicator is already on the bus while the pause runs. */
TEST_CASE("brain: llm sleeps the policy's delay after typing and before asking the model", "[brain][llm]") {
    Rig r;
    auto brain = r.make_brain(std::chrono::milliseconds{4242});
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(*r.sleep.asked == std::vector<std::chrono::milliseconds>{std::chrono::milliseconds{4242}});
    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->typing.size() == 1);
    REQUIRE(r.llm->reply_calls.load() == 1);
}

/* A generation that fails after the client's own retries is still answered: silence would leave a question
   hanging. The fallback is the fixed text, under the same trace, and the failure is logged as an Error. */
TEST_CASE("brain: a failed generation publishes the fallback reply and logs the error", "[brain][llm]") {
    btesting::LogCapture logs;
    Rig r;
    r.llm->fail_with = core::ErrorCode::llm_unavailable;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->msgs.size() == 1);
    REQUIRE(r.cap->msgs.at(0).message.text == TurnPipeline::kFallbackReply);
    REQUIRE(r.cap->msgs.at(0).trace_id == ping_trace());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::err, "llm failed").empty());
    /* The completion is counted and timed even though it produced no reply: the fallback must not read as a
       generated answer on /metrics. */
    REQUIRE(r.telemetry->llm_requests == 1);
    REQUIRE(r.telemetry->last_llm_status.load() == core::LlmStatus::unavailable);
    REQUIRE(r.telemetry->generations == 1);
}

/* The status label is the error code the client failed with — the same word the Error line carries — so an
   operator can take a spike on one series straight to its log lines. */
/* One burst, one answer: the runner hands the whole batch over once, so three messages cost one typing indicator,
   one presence pause, one generation and one reply — to the last message, with the earlier ones as context. */
TEST_CASE("brain: a burst is answered once by its last message, with one typing and one pause",
          "[brain][llm][RULE-BRAIN-02][RULE-MEMORY-04]") {
    Rig r;
    auto handler = r.make_handler(std::chrono::milliseconds{4242});
    aw::tpl::threading::CancellationTokenSource cancel;
    aw::tpl::threading::tasks::TaskGroup group;
    aw::tpl::threading::tasks::co_spawn(
        group,
        handler->handle_batch(std::deque<events::TurnRequestEvent>{event(1, "one"), event(2, "two"), event(3, "three")},
                              cancel.token()),
        [](std::exception_ptr) {});
    group.wait();
    r.bus->drain().wait();

    REQUIRE(*r.sleep.asked == std::vector<std::chrono::milliseconds>{std::chrono::milliseconds{4242}});
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.memory->reads.load() == 1);
    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->typing.size() == 1);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.reply_to_message_id == 3);
    }
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4);
    REQUIRE(r.llm->last_messages.at(0).role == "system");
    REQUIRE(r.llm->last_messages.at(1).content == "one");
    REQUIRE(r.llm->last_messages.at(2).content == "two");
    REQUIRE(r.llm->last_messages.at(3).content == "three");
}

/* A store that cannot answer is the store's own Error and counter: the reply goes out from the system text and the
   burst alone, never silence. */
TEST_CASE("brain: a failed history read is answered from the system text and the burst alone",
          "[brain][llm][RULE-MEMORY-02][E2E-MEMORY-05]") {
    Rig r;
    r.memory->fail = true;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->reads.load() == 1);
    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    }
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 2);
    REQUIRE(r.llm->last_messages.at(0).role == "system");
    REQUIRE(r.llm->last_messages.at(1).content == "hello");
}

/* The stored window is chronological turns: an outgoing message is the assistant, an incoming one the user, and the
   current message comes last. */
TEST_CASE("brain: the stored window reaches the model as alternating turns before the current message",
          "[brain][llm][RULE-MEMORY-04]") {
    Rig r;
    r.memory->history.push_back(stored(11, "her earlier reply", core::MessageDirection::outgoing));
    r.memory->history.push_back(stored(10, "his earlier question", core::MessageDirection::incoming));
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4);
    REQUIRE(r.llm->last_messages.at(1).role == "user");
    REQUIRE(r.llm->last_messages.at(1).content == "his earlier question");
    REQUIRE(r.llm->last_messages.at(2).role == "assistant");
    REQUIRE(r.llm->last_messages.at(2).content == "her earlier reply");
    REQUIRE(r.llm->last_messages.at(3).role == "user");
    REQUIRE(r.llm->last_messages.at(3).content == "hello");
}

TEST_CASE("brain: a failed generation is reported under the code it failed with", "[brain][llm]") {
    const std::array pairs{std::pair{core::ErrorCode::llm_timeout, core::LlmStatus::timeout},
                           std::pair{core::ErrorCode::llm_stream_timeout, core::LlmStatus::timeout},
                           std::pair{core::ErrorCode::llm_rate_limited, core::LlmStatus::rate_limited},
                           std::pair{core::ErrorCode::llm_invalid_response, core::LlmStatus::invalid_response}};
    for (const auto& [code, status] : pairs) {
        Rig r;
        r.llm->fail_with = code;
        auto brain = r.make_brain();
        brain->start();
        r.publish_and_settle(*brain, ping());

        REQUIRE(r.telemetry->llm_requests == 1);
        REQUIRE(r.telemetry->last_llm_status.load() == status);
    }
}

/* The query is what the semantic search embeds: the last three turns of the conversation, the burst included, in
   chronological order. A follow-up question therefore recalls what it follows, not only the message alone. */
TEST_CASE("brain: the recall query is the last three context messages", "[brain][llm]") {
    Rig r;
    r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
    r.memory->history.push_back(stored(1, "we talked about the car", core::MessageDirection::incoming));
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->embed_calls.load() == 1);
    REQUIRE(r.llm->embedded.size() == 1);
    REQUIRE(r.llm->embedded.front() == "we talked about the car\nhow was the day\nhello");
}

/* Recall's section: the store's hits reach the prompt as one system section with their provenance, and a hit that is
   already in the recent window is not repeated. */
TEST_CASE("brain: the older messages reach the prompt as a bounded excerpt section",
          "[brain][llm][RULE-MEMORY-04][RULE-MEMORY-05][E2E-MEMORY-09]") {
    Rig r;
    r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(9, "the old car story", core::MessageDirection::outgoing), 0.9F});
    r.memory->hits.push_back({stored(10, "the car question", core::MessageDirection::incoming), 0.8F});
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.telemetry->embeddings.load() == 1);
    REQUIRE(r.telemetry->searches.load() == 1);
    REQUIRE(r.telemetry->search_hits.load() == 2);
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4); /* persona, excerpt section, window, current */
    REQUIRE(r.llm->last_messages.at(1).role == "system");
    REQUIRE(r.llm->last_messages.at(1).content.contains("Ранее в этом разговоре:"));
    REQUIRE(r.llm->last_messages.at(1).content.contains("the old car story"));
    REQUIRE(r.llm->last_messages.at(1).content.contains("assistant:"));
    /* The duplicate stayed in the window only: it is shown once, as the turn it was. */
    REQUIRE(r.llm->last_messages.at(2).content == "the car question");
}

/* Best-effort by contract: an embedding or search failure is one Warn and one counter, and the reply still goes out —
   a dimension mismatch included, because that is the case an operator fixes in config. */
TEST_CASE("brain: a failed embedding or search answers without recall",
          "[brain][llm][RULE-MEMORY-02][RULE-MEMORY-05]") {
    const auto run = [](const std::optional<core::ErrorCode>& embed_failure, bool search_failure,
                        core::EmbeddingStatus expected) {
        Rig r;
        r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
        r.llm->embed_fail_with = embed_failure;
        r.memory->search_fail = search_failure;
        auto brain = r.make_brain();
        brain->start();
        r.publish_and_settle(*brain, ping());

        {
            std::scoped_lock lk(r.cap->mu);
            REQUIRE(r.cap->msgs.size() == 1);
            REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        }
        REQUIRE(r.telemetry->last_embedding_status.load() == expected);
        std::scoped_lock ll(r.llm->mu);
        for (const auto& message : r.llm->last_messages) {
            REQUIRE(!message.content.contains("Ранее в этом разговоре:"));
        }
    };
    run(core::ErrorCode::llm_unavailable, false, core::EmbeddingStatus::error);
    run(core::ErrorCode::embedding_dimension_mismatch, false, core::EmbeddingStatus::dimension_mismatch);
    run(std::nullopt, true, core::EmbeddingStatus::ok);
}

} // namespace aw::smlq_sfw::brain
