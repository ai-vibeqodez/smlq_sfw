/** @file llm_fixture.hpp The reply-path rig: the scripted telemetry, store and model, and the sequence of one turn */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_LLM_FIXTURE_HPP
#define BRAIN_TESTS_LLM_FIXTURE_HPP

/* Split from test_llm.cpp for the 500-line ceiling: a fixture a second recall test shares, not another scripted
   double. The production types and the fakes it drives stay in testing.hpp and null_memory_store.hpp. */

#include "brain/orchestrator.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/config/facts.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "handlers/echo_handler.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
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

namespace aw::smlq_sfw::brain::testing {

struct CountingTelemetry final : core::ITelemetry {
    std::atomic<int> observed{0};
    std::atomic<int> llm_requests{0};
    std::atomic<int> generations{0};
    std::atomic<int> embeddings{0};
    std::atomic<int> searches{0};
    std::atomic<int> search_hits{-1};
    std::atomic<int> recall_searched{0};
    std::atomic<int> recall_skipped{0};
    std::atomic<int> rewrite_ok{0};
    std::atomic<int> rewrite_fallback{0};
    std::atomic<int> rewrite_skipped{0};
    std::atomic<int> rerank_ok{0};
    std::atomic<int> rerank_disabled{0};
    std::atomic<int> rerank_errors{0};
    std::atomic<int> rerank_latencies{0};
    std::atomic<int> top_scores{0};
    std::atomic<float> top_score{-2.0F};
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
    void recall_gate(core::RecallGateStatus status) override {
        if (status == core::RecallGateStatus::searched) {
            ++recall_searched;
        } else {
            ++recall_skipped;
        }
    }
    void query_rewrite(core::QueryRewriteStatus status) override {
        switch (status) {
        case core::QueryRewriteStatus::ok:
            ++rewrite_ok;
            break;
        case core::QueryRewriteStatus::fallback:
            ++rewrite_fallback;
            break;
        case core::QueryRewriteStatus::skipped:
            ++rewrite_skipped;
            break;
        }
    }
    void rerank_request(core::RerankStatus status) override {
        switch (status) {
        case core::RerankStatus::ok:
            ++rerank_ok;
            break;
        case core::RerankStatus::disabled:
            ++rerank_disabled;
            break;
        case core::RerankStatus::error:
            ++rerank_errors;
            break;
        }
    }
    void observe_rerank_latency(std::chrono::duration<double>) override { ++rerank_latencies; }
    void observe_memory_search_top_score(double score) override {
        ++top_scores;
        top_score = static_cast<float>(score);
    }
};

/* The store, scripted: the handler only reads, so `history` is what it answers with. `fail` is the store's error
   path, which the handler must survive. */
struct FakeMemoryStore final : NullMemoryStore {
    std::vector<core::MemoryMessage> history;
    std::vector<core::SearchHit> hits;
    std::vector<core::UserFact> facts;
    /* The windows the handler's expansion reads, one per anchor; an anchor with none falls back to its bare hit. */
    std::vector<std::pair<core::MessageId, std::vector<core::MemoryMessage>>> windows;
    std::vector<core::MessageId> anchors;
    bool fail = false;
    bool search_fail = false;
    bool context_fail = false;
    std::atomic<int> reads{0};
    std::atomic<int> searches{0};
    std::atomic<int> contexts{0};
    std::atomic<std::size_t> last_search_limit{0};

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId trace_id, core::ChatId, std::size_t) override {
        ++reads;
        if (fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return history;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId trace_id, core::ChatId, std::string, std::vector<float>,
                     std::size_t limit) override {
        ++searches;
        last_search_limit = limit;
        if (search_fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return hits;
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    context_around(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id, std::size_t,
                   std::size_t) override {
        ++contexts;
        anchors.push_back(message_id);
        if (context_fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        for (const auto& [anchor, window] : windows)
            if (anchor == message_id) co_return window;
        for (const auto& hit : hits)
            if (hit.message.chat_id == chat_id && hit.message.message_id == message_id)
                co_return std::vector<core::MemoryMessage>{hit.message};
        for (const auto& message : history)
            if (message.chat_id == chat_id && message.message_id == message_id)
                co_return std::vector<core::MemoryMessage>{message};
        co_return std::vector<core::MemoryMessage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId, core::ChatId, double, std::size_t) override {
        co_return facts;
    }
};

/* The model, scripted: records what the reply asked and answers with a fixed reply or a fixed error, and answers the
   mood proposal with the neutral delta without recording it. The answer is ready at once, so the only real-time
   element left in the graph is the presence pause, which the rig fakes. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::atomic<int> reply_calls{0};
    std::atomic<int> mood_calls{0};
    std::atomic<int> rewrite_calls{0};
    std::atomic<int> embed_calls{0};
    std::atomic<int> rerank_calls{0};
    std::vector<cllm::ChatMessage> last_messages;
    std::vector<std::string> embedded;
    std::string last_trace;
    std::mutex mu;
    std::optional<core::ErrorCode> fail_with;
    std::optional<core::ErrorCode> embed_fail_with;
    std::optional<core::ErrorCode> rewrite_fail_with;
    std::optional<core::ErrorCode> rerank_fail_with;
    std::string rewrite_answer;
    std::optional<cllm::GenerateRequest> last_rewrite_request;
    std::function<void()> on_rewrite;
    std::string last_rerank_query;
    std::vector<std::string> last_rerank_texts;
    std::vector<float> rerank_scores;

    aw::tpl::threading::tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override {
        if (request.response_schema == cllm::ResponseSchema::attitude) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{kNeutralAttitudeAnswer}};
        }
        if (request.response_schema == cllm::ResponseSchema::mood) {
            ++mood_calls;
            co_return cllm::GenerateResponse{.reply = {}, .tool_calls = {}, .text = std::string{kNeutralMoodAnswer}};
        }
        if (request.response_schema == cllm::ResponseSchema::reply && !request.messages.empty() &&
            request.messages.front().content.starts_with("Перепиши последнюю строку")) {
            ++rewrite_calls;
            std::string answer;
            std::optional<core::ErrorCode> rewrite_failure;
            {
                std::scoped_lock lock(mu);
                last_rewrite_request = request;
                answer = rewrite_answer;
                rewrite_failure = rewrite_fail_with;
            }
            if (on_rewrite) on_rewrite();
            if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
            if (rewrite_failure) {
                co_return std::unexpected(core::Error{*rewrite_failure, "scripted rewrite failure", request.trace_id});
            }
            co_return cllm::GenerateResponse{
                .reply = std::move(answer), .tool_calls = {}, .text = {}, .prompt_tokens = 5, .completion_tokens = 2};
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
    aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    rerank(cllm::RerankRequest request) override {
        ++rerank_calls;
        std::vector<float> answer;
        std::optional<core::ErrorCode> failure;
        {
            std::scoped_lock lock(mu);
            last_rerank_query = request.query;
            last_rerank_texts = request.texts;
            answer = rerank_scores;
            failure = rerank_fail_with;
        }
        if (failure) co_return std::unexpected(core::Error{*failure, "scripted rerank failure", request.trace_id});
        co_return answer;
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
    std::shared_ptr<TestPromptSource> prompt_source = std::make_shared<TestPromptSource>("companion");
    core::FactsConfig facts_config{.enabled = false};
    RecordingSleep sleep;
    bool rerank_enabled = false;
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
            create_personality_engine(memory, telemetry), make_mood_engine(memory, telemetry),
            make_attitude_engine(memory, telemetry), make_activity_engine(telemetry), prompt_source,
            ReplyStyle{false, {}}, std::make_shared<FixedDelay>(delay), sleep, facts_config, core::UserId{},
            FakeClock{}, FixedWallClock{}, std::shared_ptr<core::IDeferredTurnStore>{}, core::PresenceConfig{},
            next_quiet_end_fn{}, std::shared_ptr<core::IToolExecutor>{}, core::LlmToolsConfig{},
            std::shared_ptr<core::channel::IChannelQueries>{}, std::shared_ptr<core::media::ITranscriber>{},
            std::shared_ptr<core::media::IImageDescriber>{}, true, std::shared_ptr<ToolIndex>{}, nonce_fn{},
            rerank_enabled));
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
inline core::TraceId ping_trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

/* The turn the intake publishes for one accepted message: the same translation, so the rig drives the handler with
   what the bus carries. */
inline events::TurnRequestEvent turn_for(ch::MessageReceivedEvent evt) {
    return events::request_for(evt);
}

inline events::TurnRequestEvent ping() {
    ch::MessageReceivedEvent evt;
    evt.trace_id = ping_trace();
    evt.message.chat_id = 77;
    evt.message.message_id = 5;
    evt.message.text = "hello";
    return turn_for(std::move(evt));
}

inline events::TurnRequestEvent event(std::int64_t message_id, std::string text) {
    ch::MessageReceivedEvent evt;
    evt.trace_id = core::SequentialTraceIdSource::for_index(static_cast<std::uint64_t>(message_id));
    evt.message.chat_id = 77;
    evt.message.message_id = message_id;
    evt.message.text = std::move(text);
    return turn_for(std::move(evt));
}

inline core::MemoryMessage stored(core::MessageId message_id, std::string text, core::MessageDirection direction) {
    core::MemoryMessage message;
    message.chat_id = 77;
    message.message_id = message_id;
    message.sender_user_id = direction == core::MessageDirection::outgoing ? 1 : 11;
    message.direction = direction;
    message.text = std::move(text);
    return message;
}

} // namespace aw::smlq_sfw::brain::testing

#endif // BRAIN_TESTS_LLM_FIXTURE_HPP
