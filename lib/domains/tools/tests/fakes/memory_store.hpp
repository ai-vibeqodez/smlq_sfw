/** @file memory_store.hpp The conversation store as a case scripts it: every call a Brain test does not use is empty,
    and the notes half records what the tools did */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_MEMORY_STORE_HPP
#define TOOLS_TESTS_FAKES_MEMORY_STORE_HPP

/* `core::IMemoryStore` with only the note calls scripted. The rest answers empty or succeeds, so a store method added
   later is answered here once instead of in every case. A case reads the calls the tools made — in order, through
   `steps` — and the failure it set answers instead of the answer. */

#include "core/storage/memory_store.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tools_test {

namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

struct FakeMemoryStore : core::IMemoryStore {
    /* The answers, in the order the store gives them: `keyword` is `notes_matching`'s and `semantic` is
       `similar_notes`'s. */
    std::vector<core::Note> keyword;
    std::vector<core::NoteHit> semantic;

    /* One failure per call, answered instead of the answer when set. */
    std::optional<core::Error> save_failure;
    std::optional<core::Error> attach_failure;
    std::optional<core::Error> keyword_failure;
    std::optional<core::Error> semantic_failure;

    /* What the tools asked, in order, apart from the notes `save_note` wrote. */
    struct Saved {
        core::ChatId chat_id;
        std::string text;
    };
    struct Attached {
        std::int64_t note_id;
        std::string model;
        std::vector<float> vector;
    };
    struct KeywordQuery {
        core::ChatId chat_id;
        std::string needle;
        std::size_t limit;
    };
    struct SemanticQuery {
        core::ChatId chat_id;
        std::string model;
        std::vector<float> vector;
        std::size_t limit;
    };
    std::vector<Saved> saves;
    std::vector<Attached> attachments;
    std::vector<KeywordQuery> keyword_queries;
    std::vector<SemanticQuery> semantic_queries;
    /* The conversation window a photo is engineered with: what `recent` was asked and what it answered. */
    struct RecentQuery {
        core::ChatId chat_id;
        std::size_t limit;
    };
    std::vector<RecentQuery> recent_queries;
    std::vector<core::MemoryMessage> window;
    std::optional<core::Error> recent_failure;

    /* The calls in the order they ran, shared with the model fake: that is how a case pins store-then-embed. */
    std::vector<std::string>* steps = nullptr;
    std::int64_t next_id = 1;

    [[nodiscard]] tasks::Task<std::expected<std::int64_t, core::Error>> save_note(core::TraceId, core::ChatId chat_id,
                                                                                  std::string text) override {
        if (steps != nullptr) steps->emplace_back("save_note");
        if (save_failure) co_return std::unexpected(*save_failure);
        saves.push_back(Saved{chat_id, std::move(text)});
        co_return next_id++;
    }

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_note_embedding(core::TraceId, std::int64_t note_id, std::string model, std::vector<float> vector) override {
        if (steps != nullptr) steps->emplace_back("save_note_embedding");
        if (attach_failure) co_return std::unexpected(*attach_failure);
        attachments.push_back(Attached{note_id, std::move(model), std::move(vector)});
        co_return std::expected<void, core::Error>{};
    }

    [[nodiscard]] tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId, core::ChatId chat_id, std::string needle, std::size_t limit) override {
        if (steps != nullptr) steps->emplace_back("notes_matching");
        keyword_queries.push_back(KeywordQuery{chat_id, std::move(needle), limit});
        if (keyword_failure) co_return std::unexpected(*keyword_failure);
        co_return keyword;
    }

    [[nodiscard]] tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId, core::ChatId chat_id, std::string model, std::vector<float> query,
                  std::size_t limit) override {
        if (steps != nullptr) steps->emplace_back("similar_notes");
        semantic_queries.push_back(SemanticQuery{chat_id, std::move(model), std::move(query), limit});
        if (semantic_failure) co_return std::unexpected(*semantic_failure);
        co_return semantic;
    }

    /* The conversation, the facts and the profile: nothing the notes tools touch, answered empty or as a success. */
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
    recent(core::TraceId, core::ChatId chat_id, std::size_t limit) override {
        recent_queries.push_back(RecentQuery{chat_id, limit});
        if (recent_failure) co_return std::unexpected(*recent_failure);
        co_return window;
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
    [[nodiscard]] tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId, core::ChatId) override {
        co_return std::optional<core::MoodRecord>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save_mood_state(core::TraceId,
                                                                                core::MoodRecord) override {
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
    [[nodiscard]] tasks::Task<std::expected<std::optional<std::int64_t>, core::Error>>
    save_web_document(core::TraceId, core::web::ContentDocument, core::Timestamp) override {
        co_return std::optional<std::int64_t>{1};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId, std::size_t) override {
        co_return std::vector<core::web::ContentDocument>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<std::int64_t>, core::Error>>
    save_web_chunks(core::TraceId, std::int64_t, std::vector<std::string>) override {
        co_return std::vector<std::int64_t>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_web_chunk_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::WebChunkHit>, core::Error>>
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

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_MEMORY_STORE_HPP
