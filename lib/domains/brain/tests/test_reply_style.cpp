/** @file test_reply_style.cpp the reply's typos: the two 2 % draws, the URL, path and identifier exclusion, a
    multi-byte character, the RU and EN layouts, the disabled path, and the rendered text reaching the bus */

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

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <memory>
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

/* The draws a test scripts, in order: the count consumed is half the contract — a disabled reply draws nothing, and a
   swap costs a rate draw and a pair draw. A pass that draws past the script answers 0, which the caller's assertion on
   `used` catches. */
struct Script {
    std::vector<std::uint32_t> values;
    std::size_t used = 0;

    [[nodiscard]] brain::typo_draw_fn draw() {
        return [this] { return used < values.size() ? values.at(used++) : 0U; };
    }
};

/* The store the reply path reads: an empty conversation, no facts and no approved profile. */
struct Store final : core::IMemoryStore {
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
        co_return std::optional<core::PersonalityProfile>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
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

/* The model: one fixed reply, which is what the typo pass then renders, and the neutral mood answer for the side call
   this file does not script. */
struct Model final : cllm::ILLMClient {
    std::string reply;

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
        co_return cllm::GenerateResponse{
            .reply = reply, .tool_calls = {}, .text = {}, .prompt_tokens = 0, .completion_tokens = 0};
    }
    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest request) override {
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "no embeddings here", request.trace_id});
    }
};

/* The reply path with every real-time element replaced: what the handler publishes is the one thing this rig reads. */
struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<btesting::RecordingTelemetry> telemetry = std::make_shared<btesting::RecordingTelemetry>();
    std::shared_ptr<Store> store = std::make_shared<Store>();
    std::shared_ptr<Model> model = std::make_shared<Model>();
    btesting::RecordingSleep sleep;

    [[nodiscard]] std::unique_ptr<brain::TurnHandler> make_handler(brain::ReplyStyle style) const {
        return std::make_unique<brain::TurnHandler>(std::make_shared<brain::TurnPipeline>(
            bus, telemetry, model, store, std::make_shared<brain::BudgetPromptBuilder>(),
            brain::create_personality_engine(store, telemetry), btesting::make_mood_engine(store, telemetry),
            btesting::make_attitude_engine(store, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), std::move(style),
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{}, btesting::FixedWallClock{}));
    }

    /* One generation on this rig's token, drained; the text the handler published is what comes back. */
    std::string run(brain::TurnHandler& handler) const {
        auto sent = std::make_shared<std::vector<std::string>>();
        auto subscription = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [sent](ch::SendMessageCommand cmd) -> tasks::Task<void> {
                sent->push_back(cmd.message.text);
                co_return;
            });
        /* The turn the intake publishes for one accepted message (core/events/turn.hpp). */
        ch::MessageReceivedEvent evt;
        evt.trace_id = core::SequentialTraceIdSource::for_index(1);
        evt.message.chat_id = 77;
        evt.message.message_id = 5;
        evt.message.text = "hello";
        aw::tpl::threading::CancellationTokenSource cancel;
        tasks::TaskGroup group;
        tasks::co_spawn(
            group, handler.handle_batch(std::deque<events::TurnRequestEvent>{events::request_for(evt)}, cancel.token()),
            [](std::exception_ptr) {});
        group.wait();
        bus->drain().wait();
        subscription.cancel();
        return sent->empty() ? std::string{} : sent->front();
    }
};

} // namespace

/* Two independent 2 % chances per reply: the first draw is one of them, and 20 of the 1,000 values is where the rate
   stops. The reply carries at most one swap, so the second draw of the same pass is its pair. */
TEST_CASE("brain: the adjacent swap fires below 2 % and the text is otherwise the model's", "[brain][style]") {
    Script script{.values = {19, 0, 20}};
    brain::ReplyStyle style{true, script.draw()};
    /* `п` and `р` exchange places: two multi-byte letters, each moved whole. */
    REQUIRE(style.render("привет") == "рпивет");
    REQUIRE(script.used == 3); /* the swap's rate and its pair, then a substitution rate that drew 20 */

    Script below{.values = {20, 20}};
    brain::ReplyStyle quiet{true, below.draw()};
    REQUIRE(quiet.render("привет") == "привет");
    REQUIRE(below.used == 2); /* both rates drew and neither fired */
}

/* A token's letters are never touched, while the words around it are: the URL, the host, the identifier and the path
   are each one word, and each is judged whole. */
TEST_CASE("brain: a URL, a path and an identifier are never edited", "[brain][style]") {
    Script script{.values = {19, 0, 20}};
    brain::ReplyStyle style{true, script.draw()};
    const std::string text = "дом example.com kMaxFacts /usr/bin/x86_64 https://t.me/smlq_bot";
    REQUIRE(style.render(text) == "одм example.com kMaxFacts /usr/bin/x86_64 https://t.me/smlq_bot");

    /* Every word is structural, so the pass has no pair to draw and leaves the reply alone. */
    Script only_tokens{.values = {19, 0, 19, 1}};
    brain::ReplyStyle tokens{true, only_tokens.draw()};
    REQUIRE(tokens.render("kMaxFacts /usr/bin/x86_64") == "kMaxFacts /usr/bin/x86_64");
}

/* Cyrillic letters are two bytes each and an emoji is four: the swap moves whole code points, never a byte, so the
   rebuilt reply is valid UTF-8 with the same characters in another order and nothing else changed. */
TEST_CASE("brain: a multi-byte character is edited whole, never a byte of it", "[brain][style]") {
    Script script{.values = {19, 0, 20}};
    brain::ReplyStyle style{true, script.draw()};
    const auto rendered = style.render("щё");
    REQUIRE(rendered == "ёщ");
    REQUIRE(rendered.size() == 4); /* two 2-byte letters: a pair of bytes, not a mangled sequence */

    /* The emoji is not a letter, so it is never part of an edit and stays exactly where it was. */
    Script with_emoji{.values = {19, 0, 20}};
    brain::ReplyStyle emoji{true, with_emoji.draw()};
    REQUIRE(emoji.render("жара😀") == "ажра😀");
}

/* The substitution takes the key beside the letter in its own layout, keeps the letter's case and prefers the side the
   third draw names. */
TEST_CASE("brain: a substitution takes the key beside it in the RU or the EN layout", "[brain][style]") {
    /* No swap, then the first letter of the word and the key to its left: `д`'s left neighbour in the RU middle row is
       `л`. */
    Script ru{.values = {20, 19, 0, 0}};
    brain::ReplyStyle russian{true, ru.draw()};
    REQUIRE(russian.render("дом") == "лом");

    /* The English layout, a capital and the key to its right: `O` becomes `P` and stays a capital. */
    Script en{.values = {20, 19, 0, 1}};
    brain::ReplyStyle english{true, en.draw()};
    REQUIRE(english.render("Okey") == "Pkey");
}

/* brain.typos_enabled is the one switch: off answers the model's reply byte for byte and draws nothing at all. */
TEST_CASE("brain: typos disabled answer the reply unchanged and draw nothing", "[brain][style]") {
    Script script{.values = {19, 0, 19, 0}};
    brain::ReplyStyle style{false, script.draw()};
    REQUIRE(style.render("привет") == "привет");
    REQUIRE(script.used == 0);

    /* Enabled with no source of randomness is the same reply, never undefined behaviour. */
    REQUIRE(brain::ReplyStyle{true, {}}.render("привет") == "привет");
}

/* The handler renders the reply before publishing it, which is what makes the channel's echo and the stored history
   match: the sent text is the swapped one, and with the flag off it is the model's. */
TEST_CASE("brain: the published reply is the rendered text", "[brain][style][llm]") {
    Rig r;
    r.model->reply = "привет";

    Script script{.values = {19, 0, 20}};
    auto styled = r.make_handler(brain::ReplyStyle{true, script.draw()});
    REQUIRE(r.run(*styled) == "рпивет");

    auto plain = r.make_handler(brain::ReplyStyle{false, {}});
    REQUIRE(r.run(*plain) == "привет");
}
