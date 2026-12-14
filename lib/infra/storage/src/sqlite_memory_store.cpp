/** @file sqlite_memory_store.cpp The IMemoryStore over SQLite: insert with dedupe, newest window, embeddings, the
    bounded semantic search, retention delete, and the facts upsert and floor.

    Every statement runs under one mutex on the calling coroutine's thread: a local file's write is microseconds, and
    a busy database is bounded by the factory's 5 s busy timeout. */
/* ponytail: a busy wait blocks a pool thread — a storage thread if it ever starves the pool. */

#include "sqlite_memory_store.hpp"

#include "sqlite_statement.hpp"
#include "sqlite_vector.hpp"
#include "storage_time.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::storage {

namespace {

constexpr const char* kInsert = "INSERT INTO conversation_messages (chat_id, message_id, sender_user_id, direction, "
                                "text, created_at, source, kind) "
                                "VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(chat_id, message_id) DO NOTHING";
/* The media text arrives here, after its message may already have been stored: the insert is the race the event lost,
   the update is the ordinary path. Only the text and the kind are the event's — the row's ids, sender and date stay
   the arrival's, which is why nothing else is in the `SET`. */
constexpr const char* kAttachMediaText =
    "INSERT INTO conversation_messages (chat_id, message_id, sender_user_id, direction, text, created_at, source, "
    "kind) "
    "VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(chat_id, message_id) DO UPDATE SET "
    "text = excluded.text, kind = excluded.kind";
constexpr const char* kSelectRecent =
    "SELECT chat_id, message_id, sender_user_id, direction, text, created_at, source, kind FROM conversation_messages "
    "WHERE chat_id = ? ORDER BY created_at DESC, id DESC LIMIT ?";
constexpr const char* kDeleteOlder = "DELETE FROM conversation_messages WHERE created_at < ?";

/* The embedding is keyed by the message row, which `SELECT id ... WHERE chat_id/message_id` finds: the caller has
   just stored the message, and a message retention already deleted inserts nothing instead of failing the write.
   `created_at` is SQLite's own clock in the store's fixed-width form, so no ambient C++ time gets into the row. */
constexpr const char* kInsertEmbedding =
    "INSERT INTO embeddings (message_row_id, model, dimension, vector, created_at) "
    "SELECT id, ?, ?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now') FROM conversation_messages "
    "WHERE chat_id = ? AND message_id = ? "
    "ON CONFLICT(message_row_id) DO UPDATE SET model = excluded.model, dimension = excluded.dimension, "
    "vector = excluded.vector, created_at = excluded.created_at";
/* The bounded candidate window: the newest kSearchCandidates embedded rows of one chat, of the query's own model and
   dimension. The join filters first, so the LIMIT counts comparable rows, not messages that happen to have none. */
constexpr const char* kSelectSearch =
    "SELECT m.chat_id, m.message_id, m.sender_user_id, m.direction, m.text, m.created_at, "
    "m.source, m.kind, e.dimension, e.vector "
    "FROM conversation_messages m JOIN embeddings e ON e.message_row_id = m.id "
    "WHERE m.chat_id = ? AND e.model = ? AND e.dimension = ? "
    "ORDER BY m.created_at DESC, m.id DESC LIMIT ?";
/* The anchor and at most `before`/`after` neighbours of its chat, in one statement. The anchor is the unique
   `(chat_id, message_id)` row; both sides scan `conversation_messages_chat_time` by the chat and the anchor's
   `(created_at, message_id)` tuple, so a boundary answers fewer rows and a removed anchor answers none. */
constexpr const char* kSelectContext =
    "WITH anchor AS ("
    "SELECT chat_id, created_at, message_id FROM conversation_messages WHERE chat_id = ? AND message_id = ?"
    "), before_rows AS ("
    "SELECT m.* FROM conversation_messages m JOIN anchor a ON m.chat_id = a.chat_id "
    "WHERE (m.created_at, m.message_id) <= (a.created_at, a.message_id) "
    "ORDER BY m.created_at DESC, m.message_id DESC LIMIT ?"
    "), after_rows AS ("
    "SELECT m.* FROM conversation_messages m JOIN anchor a ON m.chat_id = a.chat_id "
    "WHERE (m.created_at, m.message_id) > (a.created_at, a.message_id) "
    "ORDER BY m.created_at ASC, m.message_id ASC LIMIT ?"
    ") SELECT chat_id, message_id, sender_user_id, direction, text, created_at, source, kind FROM ("
    "SELECT * FROM before_rows UNION ALL SELECT * FROM after_rows) "
    "ORDER BY created_at ASC, message_id ASC";

/* One statement carries the fact store's two rules: `(chat_id, key)` is the row (a new value updates it instead of
   appending), and the `WHERE` clause on the update is the higher-confidence-wins contract — a less confident write
   leaves the stored value, confidence and `updated_at` untouched. `updated_at` is SQLite's own clock in the store's
   fixed-width text form, as an embedding's `created_at` is, so no caller needs a clock. */
constexpr const char* kUpsertFact =
    "INSERT INTO facts (chat_id, key, value, confidence, source_message_id, updated_at) "
    "VALUES (?, ?, ?, ?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now')) "
    "ON CONFLICT(chat_id, key) DO UPDATE SET "
    "value = excluded.value, confidence = excluded.confidence, "
    "source_message_id = excluded.source_message_id, updated_at = excluded.updated_at "
    "WHERE excluded.confidence >= facts.confidence";
/* The floor is compared in the statement, so the caller adds no second opinion; `id` breaks a tie of writes inside one
   clock second, because `updated_at` is whole seconds. */
constexpr const char* kSelectFacts = "SELECT chat_id, key, value, confidence, source_message_id, updated_at FROM facts "
                                     "WHERE chat_id = ? AND confidence >= ? ORDER BY updated_at DESC, id DESC LIMIT ?";

const char* direction_text(core::MessageDirection direction) {
    return direction == core::MessageDirection::outgoing ? "out" : "in";
}

/* The `kind` column's spelling of each kind, pinned by docs/MEMORY.md § Schema: a stored value that is not one of
   these is a row this store did not write, and the read says so instead of guessing `text`. */
const char* kind_text(core::MessageKind kind) {
    switch (kind) {
    case core::MessageKind::voice:
        return "voice";
    case core::MessageKind::image:
        return "image";
    case core::MessageKind::sticker:
        return "sticker";
    case core::MessageKind::video_note:
        return "video_note";
    case core::MessageKind::forwarded:
        return "forwarded";
    case core::MessageKind::text:
        break;
    }
    return "text";
}

std::optional<core::MessageKind> parse_kind(std::string_view text) {
    if (text == "text") return core::MessageKind::text;
    if (text == "voice") return core::MessageKind::voice;
    if (text == "image") return core::MessageKind::image;
    if (text == "sticker") return core::MessageKind::sticker;
    if (text == "video_note") return core::MessageKind::video_note;
    if (text == "forwarded") return core::MessageKind::forwarded;
    return std::nullopt;
}

/* 0..1 and a real number: a NaN or an infinity is no place on the confidence scale, and SQLite would store a NaN as
   NULL rather than refuse it, so the check has to happen before the bind. */
bool confidence_in_range(double value) {
    return std::isfinite(value) && value >= 0.0 && value <= 1.0;
}

/* The one refusal of a confidence outside 0..1, logged like every other failure. It is no SQLite refusal — the
   statement never runs — so it counts no `sqlite_errors_total`. */
core::Error invalid_confidence(std::string_view what, double value, const core::TraceId& trace_id) {
    const core::Error error{core::ErrorCode::fact_confidence_invalid,
                            fmt::format("{}: confidence {} is outside 0..1", what, value), trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(error.code),
               error.code_name());
    return error;
}

} // namespace

SqliteMemoryStore::SqliteMemoryStore(sqlite3* db, std::shared_ptr<core::ITelemetry> telemetry)
    : db_(db),
      telemetry_(std::move(telemetry)) {}

SqliteMemoryStore::~SqliteMemoryStore() {
    if (db_ != nullptr) sqlite3_close(db_);
}

std::expected<core::MemoryMessage, core::Error>
SqliteMemoryStore::message_from_row(sqlite3_stmt* stmt, const core::TraceId& trace_id, std::string_view what) {
    const auto created = parse_timestamp(column_text(stmt, 5));
    if (!created) {
        return std::unexpected(report(core::ErrorCode::memory_schema_error, core::SqliteErrorKind::schema,
                                      fmt::format("{}: stored created_at is not the store's ISO-8601 form", what),
                                      trace_id));
    }
    const auto kind = parse_kind(column_text(stmt, 7));
    if (!kind) {
        return std::unexpected(report(core::ErrorCode::memory_schema_error, core::SqliteErrorKind::schema,
                                      fmt::format("{}: stored kind is not one this build knows", what), trace_id));
    }
    core::MemoryMessage message;
    message.chat_id = sqlite3_column_int64(stmt, 0);
    message.message_id = sqlite3_column_int64(stmt, 1);
    message.sender_user_id = sqlite3_column_int64(stmt, 2);
    message.direction =
        column_text(stmt, 3) == "out" ? core::MessageDirection::outgoing : core::MessageDirection::incoming;
    message.text = column_text(stmt, 4);
    message.created_at = *created;
    message.source = column_text(stmt, 6);
    message.kind = *kind;
    return message;
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> SqliteMemoryStore::save(core::TraceId trace_id,
                                                                                          core::MemoryMessage message) {
    auto result = save_now(trace_id, message);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::save_now(const core::TraceId& trace_id,
                                                             const core::MemoryMessage& message) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kInsert);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save", trace_id));
    int rc = bind_i64(stmt.get(), 1, message.chat_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, message.message_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, message.sender_user_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 4, direction_text(message.direction));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 5, message.text);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 6, format_timestamp(message.created_at));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 7, message.source);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 8, kind_text(message.kind));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "save", trace_id));
    return {};
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteMemoryStore::attach_media_text(core::TraceId trace_id, core::MemoryMessage message) {
    auto result = attach_media_text_now(trace_id, message);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::attach_media_text_now(const core::TraceId& trace_id,
                                                                          const core::MemoryMessage& message) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kAttachMediaText);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "attach_media_text", trace_id));
    int rc = bind_i64(stmt.get(), 1, message.chat_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, message.message_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, message.sender_user_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 4, direction_text(message.direction));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 5, message.text);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 6, format_timestamp(message.created_at));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 7, message.source);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 8, kind_text(message.kind));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "attach_media_text", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "attach_media_text", trace_id));
    return {};
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteMemoryStore::save_embedding(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id,
                                  std::string model, std::vector<float> vector) {
    auto result = save_embedding_now(trace_id, chat_id, message_id, model, vector);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::save_embedding_now(const core::TraceId& trace_id,
                                                                       core::ChatId chat_id, core::MessageId message_id,
                                                                       const std::string& model,
                                                                       const std::vector<float>& vector) {
    std::scoped_lock lock(mutex_);
    const auto bytes = encode_vector(vector);
    if (!bytes) {
        return std::unexpected(report(core::ErrorCode::storage_query_fail, core::SqliteErrorKind::query,
                                      "embedding: the vector is too large for one BLOB", trace_id));
    }
    Statement stmt(db_, kInsertEmbedding);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save_embedding", trace_id));
    int rc = bind_text(stmt.get(), 1, model);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, static_cast<std::int64_t>(vector.size()));
    if (rc == SQLITE_OK) rc = bind_blob(stmt.get(), 3, *bytes);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 4, chat_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 5, message_id);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save_embedding", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "save_embedding", trace_id));
    return {};
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
SqliteMemoryStore::recent(core::TraceId trace_id, core::ChatId chat_id, std::size_t limit) {
    auto result = recent_now(trace_id, chat_id, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::vector<core::MemoryMessage>, core::Error>
SqliteMemoryStore::recent_now(const core::TraceId& trace_id, core::ChatId chat_id, std::size_t limit) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectRecent);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "recent", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, static_cast<std::int64_t>(limit));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "recent", trace_id));

    std::vector<core::MemoryMessage> rows;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto message = message_from_row(stmt.get(), trace_id, "recent");
        if (!message) return std::unexpected(message.error());
        rows.push_back(std::move(*message));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "recent", trace_id));
    return rows;
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::SearchHit>, core::Error>>
SqliteMemoryStore::similar_messages(core::TraceId trace_id, core::ChatId chat_id, std::string model,
                                    std::vector<float> query, std::size_t limit) {
    auto result = search_now(trace_id, chat_id, model, query, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* ponytail: application-side cosine over the newest 32 rows — a vector extension or pgvector if the window binds. */
std::expected<std::vector<core::SearchHit>, core::Error>
SqliteMemoryStore::search_now(const core::TraceId& trace_id, core::ChatId chat_id, const std::string& model,
                              const std::vector<float>& query, std::size_t limit) {
    if (query.empty() || limit == 0) return std::vector<core::SearchHit>{};
    const std::size_t dimension = query.size();
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectSearch);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "similar_messages", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, model);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(dimension));
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 4, static_cast<std::int64_t>(core::kSearchCandidates));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "similar_messages", trace_id));

    std::vector<core::SearchHit> hits;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto message = message_from_row(stmt.get(), trace_id, "similar_messages");
        if (!message) return std::unexpected(message.error());
        const auto vector =
            decode_vector(sqlite3_column_blob(stmt.get(), 9), sqlite3_column_bytes(stmt.get(), 9), dimension);
        if (!vector) continue;
        const auto score = cosine(query, *vector);
        if (!score) continue;
        hits.push_back(core::SearchHit{.message = std::move(*message), .score = static_cast<float>(*score)});
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "similar_messages", trace_id));
    std::ranges::sort(
        hits, [](const core::SearchHit& left, const core::SearchHit& right) { return left.score > right.score; });
    if (hits.size() > limit) hits.resize(limit);
    return hits;
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
SqliteMemoryStore::context_around(core::TraceId trace_id, core::ChatId chat_id, core::MessageId message_id,
                                  std::size_t before, std::size_t after) {
    auto result = context_now(trace_id, chat_id, message_id, before, after);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::vector<core::MemoryMessage>, core::Error>
SqliteMemoryStore::context_now(const core::TraceId& trace_id, core::ChatId chat_id, core::MessageId message_id,
                               std::size_t before, std::size_t after) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectContext);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "context_around", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, message_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(before) + 1);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 4, static_cast<std::int64_t>(after));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "context_around", trace_id));

    std::vector<core::MemoryMessage> rows;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto message = message_from_row(stmt.get(), trace_id, "context_around");
        if (!message) return std::unexpected(message.error());
        rows.push_back(std::move(*message));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "context_around", trace_id));
    return rows;
}

aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
SqliteMemoryStore::remove_older_than(core::TraceId trace_id, core::Timestamp cutoff) {
    auto result = remove_now(trace_id, cutoff);
    telemetry_->memory_delete(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::size_t, core::Error> SqliteMemoryStore::remove_now(const core::TraceId& trace_id,
                                                                      core::Timestamp cutoff) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kDeleteOlder);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "retention", trace_id));
    const int rc = bind_text(stmt.get(), 1, format_timestamp(cutoff));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "retention", trace_id));
    if (const int step = sqlite3_step(stmt.get()); step != SQLITE_DONE) {
        return std::unexpected(failure(step, "retention", trace_id));
    }
    return static_cast<std::size_t>(sqlite3_changes(db_));
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> SqliteMemoryStore::upsert_fact(core::TraceId trace_id,
                                                                                                 core::UserFact fact) {
    auto result = upsert_fact_now(trace_id, fact);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::upsert_fact_now(const core::TraceId& trace_id,
                                                                    const core::UserFact& fact) {
    if (!confidence_in_range(fact.confidence))
        return std::unexpected(invalid_confidence("upsert_fact", fact.confidence, trace_id));
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kUpsertFact);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "upsert_fact", trace_id));
    int rc = bind_i64(stmt.get(), 1, fact.chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, fact.key);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 3, fact.value);
    if (rc == SQLITE_OK) rc = sqlite3_bind_double(stmt.get(), 4, fact.confidence);
    if (rc == SQLITE_OK) rc = bind_optional_i64(stmt.get(), 5, fact.source_message_id);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "upsert_fact", trace_id));
    if (const int step = sqlite3_step(stmt.get()); step != SQLITE_DONE) {
        return std::unexpected(failure(step, "upsert_fact", trace_id));
    }
    return {};
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::UserFact>, core::Error>>
SqliteMemoryStore::facts_for(core::TraceId trace_id, core::ChatId chat_id, double min_confidence, std::size_t limit) {
    auto result = facts_now(trace_id, chat_id, min_confidence, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::vector<core::UserFact>, core::Error> SqliteMemoryStore::facts_now(const core::TraceId& trace_id,
                                                                                     core::ChatId chat_id,
                                                                                     double min_confidence,
                                                                                     std::size_t limit) {
    if (!confidence_in_range(min_confidence)) {
        return std::unexpected(invalid_confidence("facts_for", min_confidence, trace_id));
    }
    if (limit == 0) return std::vector<core::UserFact>{};
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectFacts);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "facts_for", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = sqlite3_bind_double(stmt.get(), 2, min_confidence);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(limit));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "facts_for", trace_id));

    std::vector<core::UserFact> rows;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        core::UserFact fact;
        fact.chat_id = sqlite3_column_int64(stmt.get(), 0);
        fact.key = column_text(stmt.get(), 1);
        fact.value = column_text(stmt.get(), 2);
        fact.confidence = sqlite3_column_double(stmt.get(), 3);
        if (sqlite3_column_type(stmt.get(), 4) != SQLITE_NULL)
            fact.source_message_id = sqlite3_column_int64(stmt.get(), 4);
        const auto updated = parse_timestamp(column_text(stmt.get(), 5));
        if (!updated) {
            return std::unexpected(report(core::ErrorCode::memory_schema_error, core::SqliteErrorKind::schema,
                                          "facts_for: stored updated_at is not the store's ISO-8601 form", trace_id));
        }
        fact.updated_at = *updated;
        rows.push_back(std::move(fact));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "facts_for", trace_id));
    return rows;
}

core::Error SqliteMemoryStore::report(core::ErrorCode code, core::SqliteErrorKind kind, std::string message,
                                      const core::TraceId& trace_id) {
    const core::Error error{code, std::move(message), trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(code),
               error.code_name());
    telemetry_->sqlite_error(kind);
    return error;
}

core::Error SqliteMemoryStore::failure(int rc, std::string_view what, const core::TraceId& trace_id) {
    core::ErrorCode code = core::ErrorCode::storage_query_fail;
    core::SqliteErrorKind kind = core::SqliteErrorKind::query;
    switch (rc & 0xFF) {
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
        code = core::ErrorCode::memory_db_busy;
        kind = core::SqliteErrorKind::busy;
        break;
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
    case SQLITE_SCHEMA:
    case SQLITE_READONLY:
        code = core::ErrorCode::memory_schema_error;
        kind = core::SqliteErrorKind::schema;
        break;
    default:
        break;
    }
    return report(code, kind, fmt::format("{} failed: {} (sqlite {})", what, sqlite3_errmsg(db_), rc), trace_id);
}

} // namespace aw::smlq_sfw::infra::storage
