/** @file sqlite_memory_store.hpp SqliteMemoryStore: IMemoryStore over one SQLite connection, serialised by a mutex */

#ifndef STORAGE_SQLITE_MEMORY_STORE_HPP
#define STORAGE_SQLITE_MEMORY_STORE_HPP

#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <sqlite3.h>

#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::storage {

/* One connection, one statement at a time. SQLite serialises writers itself; the mutex is what guarantees one writer
   transaction is open at a time in this process, and it also guards the prepared statements and `sqlite3_errmsg`.
   The calls are synchronous inside a coroutine: a local file's statements are microseconds, and a busy database is
   bounded by the 5 s `busy_timeout` the factory sets. */
class SqliteMemoryStore final : public core::IMemoryStore {
public:
    /* Takes ownership of an opened, migrated connection. */
    SqliteMemoryStore(sqlite3* db, std::shared_ptr<core::ITelemetry> telemetry);
    ~SqliteMemoryStore() override;
    SqliteMemoryStore(const SqliteMemoryStore&) = delete;
    SqliteMemoryStore& operator=(const SqliteMemoryStore&) = delete;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save(core::TraceId trace_id, core::MemoryMessage message) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    attach_media_text(core::TraceId trace_id, core::MemoryMessage message) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_embedding(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id, std::string model,
                   std::vector<float> vector) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId trace_id, core::ChatId chat_id, std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
    similar_messages(core::TraceId trace_id, core::ChatId chat_id, std::string model, std::vector<float> query,
                     std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    context_around(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id, std::size_t before,
                   std::size_t after) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
    remove_older_than(core::TraceId trace_id, core::Timestamp cutoff) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    upsert_fact(core::TraceId trace_id, core::UserFact fact) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
    facts_for(core::TraceId trace_id, core::ChatId chat_id, double min_confidence, std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PersonalityProfile>, core::Error>>
    current_personality(core::TraceId trace_id) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_personality_profile(core::TraceId trace_id, core::ProfileVersion version,
                             std::vector<core::StyleExample> examples) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::MoodRecord>, core::Error>>
    mood_state(core::TraceId trace_id, core::ChatId chat_id) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_mood_state(core::TraceId trace_id, core::MoodRecord record) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AttitudeRecord>, core::Error>>
    attitude(core::TraceId trace_id, core::ChatId chat_id) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_attitude(core::TraceId trace_id, core::AttitudeRecord record) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::int64_t, core::Error>>
    save_note(core::TraceId trace_id, core::ChatId chat_id, std::string text) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_note_embedding(core::TraceId trace_id, std::int64_t note_id, std::string model,
                        std::vector<float> vector) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId trace_id, core::ChatId chat_id, std::string needle, std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId trace_id, core::ChatId chat_id, std::string model, std::vector<float> query,
                  std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<std::int64_t>, core::Error>>
    save_web_document(core::TraceId trace_id, core::web::ContentDocument document,
                      core::Timestamp dedup_cutoff) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    recent_web_documents(core::TraceId trace_id, std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<std::int64_t>, core::Error>>
    save_web_chunks(core::TraceId trace_id, std::int64_t document_id, std::vector<std::string> chunks) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    save_web_chunk_embedding(core::TraceId trace_id, std::int64_t chunk_id, std::string model,
                             std::vector<float> vector) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::WebChunkHit>, core::Error>>
    search_web_chunks(core::TraceId trace_id, std::string model, std::vector<float> query, std::size_t limit) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::ProviderUsage>, core::Error>>
    provider_usage(core::TraceId trace_id, std::string provider, std::string day) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    add_provider_usage(core::TraceId trace_id, std::string provider, std::string day,
                       core::ProviderUsage usage) override;

private:
    std::expected<void, core::Error> save_now(const core::TraceId& trace_id, const core::MemoryMessage& message);
    std::expected<void, core::Error> attach_media_text_now(const core::TraceId& trace_id,
                                                           const core::MemoryMessage& message);
    std::expected<void, core::Error> save_embedding_now(const core::TraceId& trace_id, core::ChatId chat_id,
                                                        core::MessageId message_id, const std::string& model,
                                                        const std::vector<float>& vector);
    std::expected<std::vector<core::MemoryMessage>, core::Error> recent_now(const core::TraceId& trace_id,
                                                                            core::ChatId chat_id, std::size_t limit);
    std::expected<std::vector<core::SearchHit>, core::Error> search_now(const core::TraceId& trace_id,
                                                                        core::ChatId chat_id, const std::string& model,
                                                                        const std::vector<float>& query,
                                                                        std::size_t limit);
    std::expected<std::vector<core::MemoryMessage>, core::Error> context_now(const core::TraceId& trace_id,
                                                                             core::ChatId chat_id,
                                                                             core::MessageId message_id,
                                                                             std::size_t before, std::size_t after);
    std::expected<std::size_t, core::Error> remove_now(const core::TraceId& trace_id, core::Timestamp cutoff);
    std::expected<void, core::Error> upsert_fact_now(const core::TraceId& trace_id, const core::UserFact& fact);
    std::expected<std::vector<core::UserFact>, core::Error>
    facts_now(const core::TraceId& trace_id, core::ChatId chat_id, double min_confidence, std::size_t limit);
    std::expected<std::optional<core::PersonalityProfile>, core::Error> personality_now(const core::TraceId& trace_id);
    std::expected<void, core::Error> save_personality_now(const core::TraceId& trace_id,
                                                          const core::ProfileVersion& version,
                                                          const std::vector<core::StyleExample>& examples);
    std::expected<std::optional<core::MoodRecord>, core::Error> mood_now(const core::TraceId& trace_id,
                                                                         core::ChatId chat_id);
    std::expected<void, core::Error> save_mood_now(const core::TraceId& trace_id, const core::MoodRecord& record);
    std::expected<std::optional<core::AttitudeRecord>, core::Error> attitude_now(const core::TraceId& trace_id,
                                                                                 core::ChatId chat_id);
    std::expected<void, core::Error> save_attitude_now(const core::TraceId& trace_id,
                                                       const core::AttitudeRecord& record);
    std::expected<std::int64_t, core::Error> save_note_now(const core::TraceId& trace_id, core::ChatId chat_id,
                                                           const std::string& text);
    std::expected<void, core::Error> save_note_embedding_now(const core::TraceId& trace_id, std::int64_t note_id,
                                                             const std::string& model,
                                                             const std::vector<float>& vector);
    std::expected<std::vector<core::Note>, core::Error> notes_matching_now(const core::TraceId& trace_id,
                                                                           core::ChatId chat_id,
                                                                           const std::string& needle,
                                                                           std::size_t limit);
    std::expected<std::vector<core::NoteHit>, core::Error>
    similar_notes_now(const core::TraceId& trace_id, core::ChatId chat_id, const std::string& model,
                      const std::vector<float>& query, std::size_t limit);
    std::expected<std::optional<std::int64_t>, core::Error>
    save_web_document_now(const core::TraceId& trace_id, const core::web::ContentDocument& document,
                          core::Timestamp dedup_cutoff);
    std::expected<std::vector<core::web::ContentDocument>, core::Error>
    recent_web_documents_now(const core::TraceId& trace_id, std::size_t limit);
    std::expected<std::vector<std::int64_t>, core::Error> save_web_chunks_now(const core::TraceId& trace_id,
                                                                              std::int64_t document_id,
                                                                              const std::vector<std::string>& chunks);
    std::expected<void, core::Error> save_web_chunk_embedding_now(const core::TraceId& trace_id, std::int64_t chunk_id,
                                                                  const std::string& model,
                                                                  const std::vector<float>& vector);
    std::expected<std::vector<core::WebChunkHit>, core::Error> search_web_chunks_now(const core::TraceId& trace_id,
                                                                                     const std::string& model,
                                                                                     const std::vector<float>& query,
                                                                                     std::size_t limit);
    std::expected<std::optional<core::ProviderUsage>, core::Error>
    provider_usage_now(const core::TraceId& trace_id, const std::string& provider, const std::string& day);
    std::expected<void, core::Error> add_provider_usage_now(const core::TraceId& trace_id, const std::string& provider,
                                                            const std::string& day, const core::ProviderUsage& usage);

    /* One message row from the common projection (chat, id, sender, direction, text, date, source, kind). */
    [[nodiscard]] std::expected<core::MemoryMessage, core::Error>
    message_from_row(sqlite3_stmt* stmt, const core::TraceId& trace_id, std::string_view what);

    /* The one place a SQLite failure becomes a `core::Error`: it classifies the code, logs the line and counts
       `sqlite_errors_total`. The caller still reports the operation's own outcome. */
    [[nodiscard]] core::Error failure(int rc, std::string_view what, const core::TraceId& trace_id);

    /* The same contract for a failure SQLite did not raise itself (a row this store could not read back). */
    [[nodiscard]] core::Error report(core::ErrorCode code, core::SqliteErrorKind kind, std::string message,
                                     const core::TraceId& trace_id);

    sqlite3* db_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::mutex mutex_;
};

} // namespace aw::smlq_sfw::infra::storage

#endif // STORAGE_SQLITE_MEMORY_STORE_HPP
