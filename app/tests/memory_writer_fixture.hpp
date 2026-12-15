/** @file memory_writer_fixture.hpp The rig of the app's MemoryWriter: a store that records what the writer asked it
    in the order it asked, a model with one vector or a scripted failure, and the embedding counter the writer reports */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef APP_TESTS_MEMORY_WRITER_FIXTURE_HPP
#define APP_TESTS_MEMORY_WRITER_FIXTURE_HPP

/* Test support for the writer's cases, split from test_memory_writer.cpp for the 500-line ceiling, as the web poll's
   rig was: the cases are the writer's contracts, the rig is what they script. */

#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace core = aw::smlq_sfw::core;
namespace tasks = aw::tpl::threading::tasks;

namespace aw::smlq_sfw::app::testing::writer {

/* Records what the writer asked it to store; `fail` turns every save into the store's own failure and `fail_attach`
   the media attach into its own. The call order is the contract the writer promises: the message is stored — or its
   media text attached — before its embedding is attached. */
struct FakeStore final : core::IMemoryStore {
    std::mutex mu;
    std::vector<core::MemoryMessage> saved;
    std::vector<core::MemoryMessage> attached;
    std::vector<core::MessageId> embedding_ids;
    std::vector<std::string> embedding_models;
    std::vector<std::vector<float>> embedding_vectors;
    std::vector<std::string> order;
    int reads = 0;
    bool fail = false;
    bool fail_attach = false;

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save(core::TraceId trace_id,
                                                                     core::MemoryMessage message) override {
        std::scoped_lock lock(mu);
        order.emplace_back("save");
        saved.push_back(std::move(message));
        if (fail) {
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted", trace_id});
        }
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    attach_media_text(core::TraceId trace_id, core::MemoryMessage message) override {
        std::scoped_lock lock(mu);
        order.emplace_back("attach");
        attached.push_back(std::move(message));
        if (fail_attach) {
            co_return std::unexpected(core::Error{core::ErrorCode::memory_schema_error, "scripted", trace_id});
        }
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save_embedding(core::TraceId, core::ChatId,
                                                                               core::MessageId message_id,
                                                                               std::string model,
                                                                               std::vector<float> vector) override {
        std::scoped_lock lock(mu);
        order.emplace_back("embedding");
        embedding_ids.push_back(message_id);
        embedding_models.push_back(std::move(model));
        embedding_vectors.push_back(std::move(vector));
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t) override {
        ++reads;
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

/* The model as far as the writer sees it: one vector, or a scripted failure. */
struct FakeLlm final : core::llm::ILLMClient {
    std::mutex mu;
    std::vector<std::string> embedded;
    std::atomic<int> embed_calls{0};
    std::optional<core::ErrorCode> fail_with;

    aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        co_return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "unused", request.trace_id});
    }
    aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override {
        ++embed_calls;
        std::scoped_lock lock(mu);
        embedded.push_back(request.input);
        if (fail_with) {
            co_return std::unexpected(core::Error{*fail_with, "scripted", request.trace_id});
        }
        co_return core::llm::EmbeddingResponse{.model = "nomic-embed-test", .vector = {1.0F, 0.0F}};
    }
};

/* The embedding counter the writer reports: one per call, with the bounded label. */
struct RecordingTelemetry final : core::ITelemetry {
    std::atomic<int> ok{0};
    std::atomic<int> error{0};
    std::atomic<int> mismatch{0};

    void embedding_request(core::EmbeddingStatus status) override {
        switch (status) {
        case core::EmbeddingStatus::ok:
            ++ok;
            break;
        case core::EmbeddingStatus::dimension_mismatch:
            ++mismatch;
            break;
        case core::EmbeddingStatus::error:
            ++error;
            break;
        }
    }
};

[[nodiscard]] inline core::Timestamp at(std::int64_t unix_seconds) {
    return core::Timestamp{std::chrono::seconds{unix_seconds}};
}

} // namespace aw::smlq_sfw::app::testing::writer

#endif // APP_TESTS_MEMORY_WRITER_FIXTURE_HPP
