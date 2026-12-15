/** @file test_personality.cpp the approved profile over the store, the fallback persona, the load-time redaction and
    the redactor itself */

#include "brain/personality.hpp"

#include "telemetry/logger.hpp"
#include "testing.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

namespace {

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(1);
}

/* The store's profile surface, scripted: `answer` is what a read returns and `fail_with` its error. `saves` is what
   the engine must never call — a profile has one writer, the operator's approval, and Brain has no path to it. */
struct ProfileStore final : core::IMemoryStore {
    std::optional<core::PersonalityProfile> answer;
    std::optional<core::ErrorCode> fail_with;
    std::atomic<int> reads{0};
    std::atomic<int> saves{0};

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
    current_personality(core::TraceId trace_id) override {
        ++reads;
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted profile read failure", trace_id});
        }
        co_return answer;
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_personality_profile(core::TraceId, core::ProfileVersion, std::vector<core::StyleExample>) override {
        ++saves;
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

/* The bool form of an equality, so a failed check names the case and never decomposes its bytes: Catch2 prints the
   operands of a comparison but not of a function call. */
bool same_text(const std::string& left, const std::string& right) {
    return left == right;
}

core::PersonalityProfile profile(std::int64_t version, std::string prompt, std::vector<std::string> examples) {
    core::PersonalityProfile loaded;
    loaded.version.version = version;
    loaded.version.system_prompt = std::move(prompt);
    loaded.version.approved_at = core::Timestamp{std::chrono::seconds{1765000000}};
    for (auto& text : examples)
        loaded.examples.push_back(core::StyleExample{.text = std::move(text), .mood = {}});
    return loaded;
}

} // namespace

TEST_CASE("brain: the approved profile is what the engine answers, and its version is logged", "[brain][personality]") {
    auto store = std::make_shared<ProfileStore>();
    store->answer = profile(4, "Ты — Саманта.", {"ну привет", "ага, ясно"});
    auto telemetry = std::make_shared<brain::testing::RecordingTelemetry>();
    brain::testing::LogCapture logs;

    auto engine = brain::create_personality_engine(store, telemetry);
    /* Before the first refresh the engine answers the configured persona: a reply is never built on nothing. */
    REQUIRE(engine->system_prompt("fallback persona") == "fallback persona");
    REQUIRE(engine->profile().version.version == 0);
    REQUIRE(engine->style_examples(core::MoodLabel::neutral).empty());

    engine->refresh(trace()).wait();

    REQUIRE(store->reads.load() == 1);
    REQUIRE(store->saves.load() == 0);
    REQUIRE(engine->profile().version.version == 4);
    REQUIRE(engine->system_prompt("fallback persona") == "Ты — Саманта.");
    REQUIRE(engine->profile().version.approved_at == core::Timestamp{std::chrono::seconds{1765000000}});
    REQUIRE(engine->style_examples(core::MoodLabel::neutral).size() == 2);
    REQUIRE(engine->profile().examples.at(0).text == "ну привет");
    REQUIRE(engine->profile().examples.at(1).text == "ага, ясно");
    REQUIRE(telemetry->profile_loads.load() == 1);
    REQUIRE(telemetry->loaded_version.load() == 4);
    /* The gauges carry the identity of the profile every later reply is built on. */
    REQUIRE(telemetry->profile_version.load() == 4);
    REQUIRE(telemetry->profile_examples.load() == 2);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::info, "personality loaded version=4 examples=2").empty());
    /* The version is logged, the text never. */
    REQUIRE(logs.line_containing(spdlog::level::info, "ну привет").empty());
    REQUIRE(logs.line_containing(spdlog::level::info, "Ты — Саманта.").empty());
}

/* The label decides the order the examples reach the prompt in: the ones approved for that mood first, then the ones
   approved for any mood, then the rest — an unknown tag is used last, never dropped — and the section's own cap cuts
   the tail, so a bank that covers three moods still hands over at most five. */
TEST_CASE("brain: the examples are ordered by the mood label, and an untagged one ranks next", "[brain][personality]") {
    auto store = std::make_shared<ProfileStore>();
    core::PersonalityProfile loaded = profile(2, "Ты — Саманта.", {});
    loaded.examples = {
        {.text = "весёлый раз", .mood = "happy"},
        {.text = "чужой тег", .mood = "angry"},
        {.text = "без тега", .mood = {}},
        {.text = "грустный раз", .mood = "sad"},
    };
    store->answer = loaded;
    auto engine = brain::create_personality_engine(store, std::make_shared<brain::testing::RecordingTelemetry>());
    engine->refresh(trace()).wait();

    const auto sad = engine->style_examples(core::MoodLabel::sad);
    REQUIRE(sad.size() == 4);
    REQUIRE(sad.at(0).text == "грустный раз");
    REQUIRE(sad.at(1).text == "без тега");
    /* The rest keep the approval order: an example for another mood is a voice anchor too, just a worse one. */
    REQUIRE(sad.at(2).text == "весёлый раз");
    REQUIRE(sad.at(3).text == "чужой тег");

    const auto neutral = engine->style_examples(core::MoodLabel::neutral);
    REQUIRE(neutral.at(0).text == "без тега");
    REQUIRE(neutral.at(1).text == "весёлый раз");
    REQUIRE(neutral.at(3).text == "грустный раз");

    /* A bank at the approval's own cap is ordered whole and then cut to the section's five. */
    core::PersonalityProfile bank = profile(3, "Ты — Саманта.", {});
    for (std::size_t index = 0; index < brain::kMaxStoredStyleExamples; ++index) {
        bank.examples.push_back({.text = fmt::format("example {}", index), .mood = "happy"});
    }
    store->answer = bank;
    engine->refresh(trace()).wait();
    const auto happy = engine->style_examples(core::MoodLabel::happy);
    REQUIRE(happy.size() == brain::kMaxStyleExamples);
    REQUIRE(happy.at(0).text == "example 0");
    REQUIRE(happy.at(4).text == "example 4");
}

TEST_CASE("brain: a store with no approved profile falls back to llm.system_prompt at Warn", "[brain][personality]") {
    auto store = std::make_shared<ProfileStore>();
    auto telemetry = std::make_shared<brain::testing::RecordingTelemetry>();
    brain::testing::LogCapture logs;
    auto engine = brain::create_personality_engine(store, telemetry);

    engine->refresh(trace()).wait();

    REQUIRE(engine->system_prompt("fallback persona") == "fallback persona");
    REQUIRE(engine->profile().version.version == 0);
    REQUIRE(engine->style_examples(core::MoodLabel::neutral).empty());
    REQUIRE(telemetry->loaded_version.load() == 0);
    REQUIRE(telemetry->profile_version.load() == 0);
    REQUIRE(telemetry->profile_examples.load() == 0);
    const auto line = logs.line_containing(spdlog::level::warn, "personality unavailable");
    REQUIRE_FALSE(line.empty());
    REQUIRE(line.contains("code=502 (personality_data_unavailable)"));
    REQUIRE(line.contains("llm.system_prompt"));
}

TEST_CASE("brain: a profile that cannot be read drops the previous one, and the engine never writes",
          "[brain][personality]") {
    auto store = std::make_shared<ProfileStore>();
    store->answer = profile(2, "Ты — Саманта.", {"ну привет"});
    auto telemetry = std::make_shared<brain::testing::RecordingTelemetry>();
    brain::testing::LogCapture logs;
    auto engine = brain::create_personality_engine(store, telemetry);

    engine->refresh(trace()).wait();
    REQUIRE(engine->system_prompt("fallback persona") == "Ты — Саманта.");

    /* A read that fails now is not a profile the reply may still use: the configured persona takes over. */
    store->fail_with = core::ErrorCode::storage_query_fail;
    engine->refresh(trace()).wait();
    REQUIRE(engine->system_prompt("fallback persona") == "fallback persona");
    REQUIRE(engine->style_examples(core::MoodLabel::neutral).empty());
    REQUIRE(telemetry->loaded_version.load() == 0);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "personality unavailable").empty());
    /* There is no write path: an unapproved edit is impossible by construction. */
    REQUIRE(store->saves.load() == 0);
}

TEST_CASE("brain: a stored profile is redacted once more before the prompt", "[brain][personality]") {
    auto store = std::make_shared<ProfileStore>();
    store->answer = profile(7, "Мой номер +7 (916) 123-45-67, пиши на sam@example.com",
                            {"ключ sk-0123456789abcdefghijklmnopqrstuvwxyz"});
    auto telemetry = std::make_shared<brain::testing::RecordingTelemetry>();
    brain::testing::LogCapture logs;
    auto engine = brain::create_personality_engine(store, telemetry);

    engine->refresh(trace()).wait();

    const std::string prompt{engine->system_prompt("fallback persona")};
    REQUIRE(prompt.contains("[redacted]"));
    REQUIRE_FALSE(prompt.contains("916"));
    REQUIRE_FALSE(prompt.contains("sam@example.com"));
    REQUIRE(engine->style_examples(core::MoodLabel::neutral).size() == 1);
    REQUIRE_FALSE(engine->profile().examples.at(0).text.contains("sk-0123456789"));
    /* Three matches: the phone number, the address and the token. */
    REQUIRE(telemetry->redacted.load() == 3);
    REQUIRE(telemetry->loaded_version.load() == 7);
    /* Whatever was removed never reaches a log line. */
    REQUIRE(logs.line_containing(spdlog::level::info, "916").empty());
    REQUIRE(logs.line_containing(spdlog::level::debug, "916").empty());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "personality redacted 3 item(s)").empty());
}

TEST_CASE("brain: the redactor removes what must never reach the prompt, and a second pass changes nothing",
          "[brain][personality]") {
    struct Case {
        std::string text;
        std::string_view must_not_contain;
        std::size_t removed;
    };
    const std::vector<Case> cases{
        {"звони +7 (916) 123-45-67", "916", 1},
        {"звони 89161234567", "89161234567", 1},
        {"пиши на sam@example.com", "sam@example.com", 1},
        {"страница https://user:pass@example.com/x", "user:pass", 1},
        {"ключ sk-0123456789abcdefghijklmnopqrstuvwxyz", "sk-0123456789", 1},
        {"уже [redacted] в тексте", "", 0},
        {"1 000 000 рублей", "", 0},
        {"привет, как дела?", "", 0},
    };
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const auto& item = cases.at(index);
        /* The index is all a failure may name: the case's own bytes are what this test exists to keep out of logs
           and failure messages, so no assertion here decomposes them. */
        INFO("redaction case " << index);
        const auto redacted = brain::redact_personality_text(item.text);
        REQUIRE(redacted.removed == item.removed);
        if (item.removed > 0) {
            REQUIRE(redacted.text.contains("[redacted]"));
            REQUIRE_FALSE(redacted.text.contains(item.must_not_contain));
        } else {
            /* An input with nothing to redact must come back unchanged; `same_text` keeps both strings out of the
               failure message. */
            REQUIRE(same_text(redacted.text, item.text));
        }
        /* Idempotent: the marker is kept, so a stored profile re-read costs nothing. */
        const auto again = brain::redact_personality_text(redacted.text);
        REQUIRE(again.removed == 0);
        REQUIRE(same_text(again.text, redacted.text));
    }
}
