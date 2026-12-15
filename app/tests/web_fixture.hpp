/** @file web_fixture.hpp The rig of the web poll: a scripted source, a store that records what the poll offered it and
    can refuse a call, a scripted embedding client, the recording telemetry, the bus with one subscriber, a hand-set
    clock and a sleeper that never waits — and one run of the loop to its cancellation */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef APP_TESTS_WEB_FIXTURE_HPP
#define APP_TESTS_WEB_FIXTURE_HPP

/* Test support for the Web phase's poll, split from the cases so `test_web_ingest.cpp` (the cadence, the dedup and
   the failures) and `test_web_chunks.cpp` (the chunking and the embeddings) share one rig rather than a copy. */

#include "core/events/web.hpp"
#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/trace_id.hpp"

#include "wiring/web_ingest.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::app::testing::web {

namespace tasks = aw::tpl::threading::tasks;

/* 2025-12-09T00:00:00Z, and the poll's two bounds as the production graph sets them. */
inline constexpr std::int64_t kT0 = 1765238400;
inline constexpr auto kInterval = std::chrono::minutes{15};
inline constexpr auto kWindow = std::chrono::minutes{60};

[[nodiscard]] inline core::Timestamp at(std::int64_t unix_seconds) {
    return core::Timestamp{std::chrono::seconds{unix_seconds}};
}

[[nodiscard]] inline std::chrono::system_clock::time_point after(std::chrono::minutes offset) {
    return std::chrono::system_clock::time_point{std::chrono::seconds{kT0}} + offset;
}

/* One document of `path` under example.com with the given text, fetched at kT0. */
[[nodiscard]] inline core::web::ContentDocument document(std::string path, std::string excerpt) {
    core::web::ContentDocument doc;
    doc.title = "T";
    doc.source_url = "https://example.com/feed";
    doc.canonical_url = "https://example.com/" + path;
    doc.excerpt = std::move(excerpt);
    doc.fetched_at = at(kT0);
    return doc;
}

using Documents = std::expected<std::vector<core::web::ContentDocument>, core::Error>;

/* The source as far as the poll sees it: every fetch answered from a script, one entry per call in order; past the
   script a fetch fails like a feed that is down. */
struct FakeSource final : core::web::IWebContentSource {
    std::vector<Documents> script;
    std::vector<std::string> asked;
    std::size_t next = 0;

    [[nodiscard]] tasks::Task<Documents> fetch(std::string url, core::TraceId) override {
        asked.push_back(std::move(url));
        if (next >= script.size()) {
            co_return std::unexpected(core::Error{core::ErrorCode::web_fetch_fail, "script exhausted"});
        }
        co_return std::move(script.at(next++));
    }
};

/* Records every document the poll offered the store with the cutoff it judged it by, and every chunk and vector it
   offered after it; `fail_next` makes the next save the store's own failure, `answer` is what every other save says —
   the row's id, or empty for a repeat. */
struct FakeStore final : core::IMemoryStore {
    struct Offered {
        core::web::ContentDocument document;
        core::Timestamp cutoff;
    };
    struct Chunks {
        std::int64_t document_id;
        std::vector<std::string> texts;
    };
    std::vector<Offered> offered;
    std::vector<Chunks> chunks;
    std::vector<std::pair<std::int64_t, std::string>> chunk_embeddings;
    bool fail_next = false;
    std::optional<std::int64_t> answer = std::int64_t{7};

    [[nodiscard]] tasks::Task<std::expected<std::optional<std::int64_t>, core::Error>>
    save_web_document(core::TraceId, core::web::ContentDocument document, core::Timestamp cutoff) override {
        offered.push_back(Offered{std::move(document), cutoff});
        if (fail_next) {
            fail_next = false;
            co_return std::unexpected(core::Error{core::ErrorCode::storage_query_fail, "scripted"});
        }
        co_return answer;
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId, std::size_t) override {
        co_return std::vector<core::web::ContentDocument>{};
    }
    /* The row ids a store would answer: the document's id times 100 plus the chunk's place, so a case can tell
       which document a vector was offered for. An empty list is no transaction at all. */
    [[nodiscard]] tasks::Task<std::expected<std::vector<std::int64_t>, core::Error>>
    save_web_chunks(core::TraceId, std::int64_t document_id, std::vector<std::string> texts) override {
        std::vector<std::int64_t> ids;
        ids.reserve(texts.size());
        for (std::size_t index = 0; index < texts.size(); ++index) {
            ids.push_back((document_id * 100) + static_cast<std::int64_t>(index));
        }
        chunks.push_back(Chunks{document_id, std::move(texts)});
        co_return ids;
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_web_chunk_embedding(core::TraceId, std::int64_t chunk_id, std::string model, std::vector<float>) override {
        chunk_embeddings.emplace_back(chunk_id, std::move(model));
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
    /* Nothing else is what these cases script: every other call answers an empty store and a save that stores
       nothing. */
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
    [[nodiscard]] tasks::Task<std::expected<std::int64_t, core::Error>> save_note(core::TraceId, core::ChatId,
                                                                                  std::string) override {
        co_return std::int64_t{0};
    }
    [[nodiscard]] tasks::Task<std::expected<void, core::Error>>
    save_note_embedding(core::TraceId, std::int64_t, std::string, std::vector<float>) override {
        co_return std::expected<void, core::Error>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId, core::ChatId, std::string, std::size_t) override {
        co_return std::vector<core::Note>{};
    }
    [[nodiscard]] tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId, core::ChatId, std::string, std::vector<float>, std::size_t) override {
        co_return std::vector<core::NoteHit>{};
    }
};

/* The embedding client, scripted: every input recorded, and the calls whose place is in `fail_at` answered with one
   failure — no retry is ever asked of it. */
struct FakeLlm final : core::llm::ILLMClient {
    std::vector<std::string> inputs;
    std::vector<std::size_t> fail_at;
    /* Called at the start of every call: a case cancels the loop from here, as shutdown would mid-embedding. */
    std::function<void()> on_embed;

    [[nodiscard]] tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest, aw::tpl::threading::CancellationToken) override {
        co_return std::unexpected(core::Error{core::ErrorCode::llm_unavailable, "the poll never generates"});
    }
    [[nodiscard]] tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override {
        if (on_embed) on_embed();
        const auto place = inputs.size();
        inputs.push_back(std::move(request.input));
        for (const auto failing : fail_at) {
            if (failing == place) {
                co_return std::unexpected(
                    core::Error{core::ErrorCode::llm_unavailable, "scripted embedding failure", request.trace_id});
            }
        }
        co_return core::llm::EmbeddingResponse{.model = "scripted-embed", .vector = {1.0F, 0.0F}};
    }
};

/* The poll's own counters and the embedding calls it made, by outcome. */
struct Recorder final : core::ITelemetry {
    std::atomic<int> stored{0};
    std::atomic<int> duplicate{0};
    std::atomic<int> error{0};
    std::atomic<int> embeddings_ok{0};
    std::atomic<int> embeddings_error{0};

    void web_item(core::WebItemStatus status) override {
        switch (status) {
        case core::WebItemStatus::stored:
            ++stored;
            break;
        case core::WebItemStatus::duplicate:
            ++duplicate;
            break;
        case core::WebItemStatus::error:
            ++error;
            break;
        }
    }
    void embedding_request(core::EmbeddingStatus status) override {
        if (status == core::EmbeddingStatus::ok) {
            ++embeddings_ok;
        } else {
            ++embeddings_error;
        }
    }
};

/* The bus's one subscriber: a handler object, so the state it records into outlives the call by construction, and a
   coroutine that never suspends. */
struct EventSink {
    struct Received {
        std::mutex mu;
        std::vector<core::events::WebContentEvent> events;
    };
    std::shared_ptr<Received> received = std::make_shared<Received>();

    [[nodiscard]] tasks::Task<void> operator()(core::events::WebContentEvent event) const {
        std::scoped_lock lock(received->mu);
        received->events.push_back(std::move(event));
        co_return;
    }
};

/* A clock the test sets: the n-th read answers the n-th instant, the last one for every read after. */
struct StepClock {
    std::vector<std::chrono::system_clock::time_point> instants;
    mutable std::size_t calls = 0;

    [[nodiscard]] std::chrono::system_clock::time_point operator()() const {
        const auto index = calls < instants.size() ? calls : instants.size() - 1;
        ++calls;
        return instants.at(index);
    }
};

/* The sleeper never waits: the first `allowed` sleeps return at once, the one after them throws, which is how
   shutdown cancels the loop. Every wait asked for is recorded. */
struct ScriptedSleep {
    /* Shared: the poll holds a copy of this object inside its std::function, and the case reads the copy's record. */
    std::shared_ptr<std::vector<std::chrono::milliseconds>> waits =
        std::make_shared<std::vector<std::chrono::milliseconds>>();
    std::size_t allowed = 0;

    [[nodiscard]] tasks::detail::CancelableSleepAwaiter operator()(std::chrono::milliseconds delay,
                                                                   aw::tpl::threading::CancellationToken token) const {
        waits->push_back(delay);
        if (waits->size() > allowed) throw aw::tpl::OperationCanceledException{};
        return {std::chrono::milliseconds{0}, token};
    }
};

[[nodiscard]] inline std::vector<std::string> canonicals(const std::vector<core::events::WebContentEvent>& events) {
    std::vector<std::string> result;
    result.reserve(events.size());
    for (const auto& event : events) {
        result.push_back(event.document.canonical_url);
    }
    return result;
}

/* Runs the loop over `cancel` until it is cancelled and checks it ended without an error escaping; the cancellation
   is the sleeper's, or one the case asks for itself from inside the poll. */
inline void run_to_cancel(app::wiring::WebIngest& ingest, aw::tpl::threading::CancellationTokenSource& cancel) {
    tasks::TaskGroup group;
    std::exception_ptr error;
    tasks::co_spawn(group, ingest.run(cancel.token()), [&error](std::exception_ptr ep) { error = ep; });
    group.wait();
    REQUIRE(!error);
}

/* The same with a source of the rig's own: the sleeper's throw is what cancels the loop. */
inline void run_to_cancel(app::wiring::WebIngest& ingest) {
    aw::tpl::threading::CancellationTokenSource cancel;
    run_to_cancel(ingest, cancel);
}

} // namespace aw::smlq_sfw::app::testing::web

#endif // APP_TESTS_WEB_FIXTURE_HPP
