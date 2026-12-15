/** @file brain_test.cpp the production graph with the model replaced by a fixed reply; create_orchestrator's
    wiring */

#include "brain/orchestrator.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/events/turn.hpp"
#include "core/llm/illm_client.hpp"

#include "testing.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace aw::smlq_sfw::brain {
namespace {

/* The production graph with the model replaced: answers at once with a fixed reply, and counts what it was
   asked. The delay policy and the sleeper are the real ones, so this test pins that the composition root gets
   the production pause — the reply cannot land before the 1.5 s minimum — and that stop() cancels it. */
/* The production factory reads memory; this test is about the wiring, so an empty store is enough. */
struct EmptyMemoryStore final : core::IMemoryStore {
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
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::ProviderUsage>, core::Error>>
    provider_usage(core::TraceId, std::string, std::string) override {
        co_return std::optional<core::ProviderUsage>{};
    }
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    add_provider_usage(core::TraceId, std::string, std::string, core::ProviderUsage) override {
        co_return std::expected<void, core::Error>{};
    }
};

struct FixedLlm final : core::llm::ILLMClient {
    std::atomic<int> calls{0};
    std::string last_text;

    aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        ++calls;
        last_text = request.messages.back().content;
        co_return core::llm::GenerateResponse{
            .reply = "pong", .tool_calls = {}, .text = {}, .prompt_tokens = 3, .completion_tokens = 1};
    }
    aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest) override {
        co_return core::llm::EmbeddingResponse{.model = "test", .vector = {1.0F, 0.0F}};
    }
};

} // namespace

/* create_orchestrator is the production wiring: NaturalEchoDelay, async_sleep and the two clocks, the set the
   composition root must not name. Its contract is that it builds an orchestrator that participates in a real bus
   and shuts down cleanly; the delay policy's range is NaturalEchoDelay's own test, the reply path is test_llm's.
   What is observable from outside is what the handler puts on the bus: the typing indicator, which precedes the
   production delay, and the reply, which follows it — and a stop() that does not wait the delay out. The bus
   carries the turn request the app's intake publishes, so that is what this publishes. */
TEST_CASE("brain: create_orchestrator wires the production set onto a real bus", "[brain]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    std::promise<void> typing_sent;
    std::atomic<int> replies{0};
    auto typing_sub = bus->subscribe<core::channel::SendTypingCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [&typing_sent](core::channel::SendTypingCommand) -> aw::tpl::threading::tasks::Task<void> {
            typing_sent.set_value();
            co_return;
        });
    auto reply_sub = bus->subscribe<core::channel::SendMessageCommand>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [&replies](core::channel::SendMessageCommand) -> aw::tpl::threading::tasks::Task<void> {
            replies.fetch_add(1);
            co_return;
        });
    auto llm = std::make_shared<FixedLlm>();

    auto created =
        create_orchestrator(bus, std::make_shared<core::ITelemetry>(), llm, std::make_shared<EmptyMemoryStore>(),
                            nullptr, nullptr, std::make_shared<testing::TestPromptSource>("you are a test"),
                            testing::kHusbandUserId, core::FactsConfig{}, core::BrainConfig{}, core::ProactiveConfig{},
                            core::QuietHoursConfig{}, core::PresenceConfig{}, core::LlmToolsConfig{});
    REQUIRE(created.orchestrator != nullptr);
    /* The engine is built whether or not initiative is switched on: the policy is what answers `disabled`, so the run
       has one code path and one place that knows the switch. */
    REQUIRE(created.proactive != nullptr);
    auto orchestrator = std::move(created.orchestrator);
    orchestrator->start();

    core::channel::MessageReceivedEvent evt;
    evt.trace_id = "0123456789abcdef";
    evt.message.chat_id = 100;
    evt.message.message_id = 1;
    evt.message.text = "ping";
    auto typed = typing_sent.get_future();
    bus->publish(core::events::request_for(evt));
    REQUIRE(typed.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
    /* Still inside the production presence pause: the model has not been asked yet. */
    REQUIRE(llm->calls.load() == 0);

    /* The handler is now parked in the production 1.5–3.0 s sleep. A stop() under a second means the real sleeper was
       cancelled, not waited out — and the handler is joined before stop() returns, so the reply it would have
       published can never arrive afterwards. */
    const auto t0 = std::chrono::steady_clock::now();
    orchestrator->stop();
    REQUIRE(std::chrono::steady_clock::now() - t0 < std::chrono::seconds{1});
    orchestrator->stop(); /* idempotent, as the contract promises */
    bus->drain().wait();
    REQUIRE(replies.load() == 0);
    REQUIRE(llm->calls.load() == 0);
}

} // namespace aw::smlq_sfw::brain
