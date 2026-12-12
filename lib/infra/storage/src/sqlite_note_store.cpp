/** @file sqlite_note_store.cpp The note half of SqliteMemoryStore: the chat's notes, the keyword scan and the vector
    ranking that finds them by meaning */

/* Split from sqlite_memory_store.cpp for the 500-line ceiling, as the mood and personality halves were: the notes are
   their own table pair with their own contract, and the class is still one object over one connection and one mutex. */

#include "sqlite_memory_store.hpp"

#include "sqlite_statement.hpp"
#include "sqlite_vector.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::storage {

namespace {

/* The count and the insert are one statement, so the per-chat ceiling holds even against a second writer: the
   subquery decides before the row exists, and `sqlite3_changes` tells the refused save from the stored one.
   `created_at` is SQLite's own UTC clock in the store's fixed-width form, so no caller needs a clock. */
constexpr const char* kInsertNote = "INSERT INTO notes (chat_id, text, created_at) "
                                    "SELECT ?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now') "
                                    "WHERE (SELECT COUNT(*) FROM notes WHERE chat_id = ?) < ?";
constexpr const char* kUpsertNoteEmbedding =
    "INSERT INTO note_embeddings (note_id, model, dimension, vector, created_at) VALUES (?, ?, ?, ?, "
    "strftime('%Y-%m-%dT%H:%M:%SZ','now')) "
    "ON CONFLICT(note_id) DO UPDATE SET model = excluded.model, dimension = excluded.dimension, "
    "vector = excluded.vector, created_at = excluded.created_at";
constexpr const char* kSelectNotesMatching = "SELECT id, text FROM notes WHERE chat_id = ? AND text LIKE ? ESCAPE '\\' "
                                             "ORDER BY created_at DESC, id DESC LIMIT ?";
constexpr const char* kSelectNotesSearch =
    "SELECT n.id, n.text, e.dimension, e.vector FROM notes n JOIN note_embeddings e ON e.note_id = n.id "
    "WHERE n.chat_id = ? AND e.model = ? AND e.dimension = ? "
    "ORDER BY n.created_at DESC, n.id DESC LIMIT ?";

/* Code points, as the note ceiling counts them: a Cyrillic letter is one, not two. A byte that does not continue a
   sequence starts one, so a malformed string still answers a bound instead of a count of its bytes. */
std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return (static_cast<unsigned char>(byte) & 0xC0) != 0x80; }));
}

/* The `LIKE` pattern for a literal needle: `%`, `_` and the escape character itself are backslash-escaped, so a code
   the user kept is matched literally instead of as a wildcard. */
std::string like_pattern(std::string_view needle) {
    std::string pattern;
    pattern.reserve(needle.size() + 2);
    pattern.push_back('%');
    for (const char byte : needle) {
        if (byte == '\\' || byte == '%' || byte == '_') pattern.push_back('\\');
        pattern.push_back(byte);
    }
    pattern.push_back('%');
    return pattern;
}

/* The one refusal of a note outside 1..kMaxNoteChars. It is no SQLite refusal — the statement never runs — so it
   counts no `sqlite_errors_total`, and the text itself is never in the line. */
core::Error invalid_note(std::string_view what, const core::TraceId& trace_id) {
    const core::Error error{core::ErrorCode::note_text_invalid,
                            fmt::format("{}: the note is not 1..{} code points", what, core::kMaxNoteChars), trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(error.code),
               error.code_name());
    return error;
}

/* A save past the per-chat ceiling: likewise the statement ran and inserted nothing, so it is the store's refusal and
   not a SQLite failure. The chat is named, the note is not. */
core::Error note_limit(std::string_view what, core::ChatId chat_id, const core::TraceId& trace_id) {
    const core::Error error{core::ErrorCode::note_limit_reached,
                            fmt::format("{}: chat {} already holds {} notes", what, chat_id, core::kMaxNotesPerChat),
                            trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(error.code),
               error.code_name());
    return error;
}

} // namespace

aw::tpl::threading::tasks::Task<std::expected<std::int64_t, core::Error>>
SqliteMemoryStore::save_note(core::TraceId trace_id, core::ChatId chat_id, std::string text) {
    auto result = save_note_now(trace_id, chat_id, text);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::int64_t, core::Error>
SqliteMemoryStore::save_note_now(const core::TraceId& trace_id, core::ChatId chat_id, const std::string& text) {
    if (text.empty() || code_points(text) > core::kMaxNoteChars) {
        return std::unexpected(invalid_note("save_note", trace_id));
    }
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kInsertNote);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save_note", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, text);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, chat_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 4, static_cast<std::int64_t>(core::kMaxNotesPerChat));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save_note", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "save_note", trace_id));
    if (sqlite3_changes(db_) == 0) return std::unexpected(note_limit("save_note", chat_id, trace_id));
    return sqlite3_last_insert_rowid(db_);
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteMemoryStore::save_note_embedding(core::TraceId trace_id, std::int64_t note_id, std::string model,
                                       std::vector<float> vector) {
    auto result = save_note_embedding_now(trace_id, note_id, model, vector);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::save_note_embedding_now(const core::TraceId& trace_id,
                                                                            std::int64_t note_id,
                                                                            const std::string& model,
                                                                            const std::vector<float>& vector) {
    std::scoped_lock lock(mutex_);
    const auto bytes = encode_vector(vector);
    if (!bytes) {
        return std::unexpected(report(core::ErrorCode::storage_query_fail, core::SqliteErrorKind::query,
                                      "save_note_embedding: the vector is too large for one BLOB", trace_id));
    }
    Statement stmt(db_, kUpsertNoteEmbedding);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save_note_embedding", trace_id));
    int rc = bind_i64(stmt.get(), 1, note_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, model);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(vector.size()));
    if (rc == SQLITE_OK) rc = bind_blob(stmt.get(), 4, *bytes);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save_note_embedding", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "save_note_embedding", trace_id));
    return {};
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
SqliteMemoryStore::notes_matching(core::TraceId trace_id, core::ChatId chat_id, std::string needle, std::size_t limit) {
    auto result = notes_matching_now(trace_id, chat_id, needle, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* ponytail: a LIKE scan, ASCII case-insensitive only — an FTS5 index if the scan or Russian case binds. */
std::expected<std::vector<core::Note>, core::Error> SqliteMemoryStore::notes_matching_now(const core::TraceId& trace_id,
                                                                                          core::ChatId chat_id,
                                                                                          const std::string& needle,
                                                                                          std::size_t limit) {
    if (needle.empty() || limit == 0) return std::vector<core::Note>{};
    const std::string pattern = like_pattern(needle);
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectNotesMatching);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "notes_matching", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, pattern);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(limit));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "notes_matching", trace_id));

    std::vector<core::Note> notes;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        core::Note note;
        note.id = sqlite3_column_int64(stmt.get(), 0);
        note.text = column_text(stmt.get(), 1);
        notes.push_back(std::move(note));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "notes_matching", trace_id));
    return notes;
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
SqliteMemoryStore::similar_notes(core::TraceId trace_id, core::ChatId chat_id, std::string model,
                                 std::vector<float> query, std::size_t limit) {
    auto result = similar_notes_now(trace_id, chat_id, model, query, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* The bounded candidate window and the arithmetic are the message search's: the join filters by model and dimension
   first, so the LIMIT counts comparable notes, and a BLOB this store did not write is skipped, never reinterpreted. */
std::expected<std::vector<core::NoteHit>, core::Error>
SqliteMemoryStore::similar_notes_now(const core::TraceId& trace_id, core::ChatId chat_id, const std::string& model,
                                     const std::vector<float>& query, std::size_t limit) {
    if (query.empty() || limit == 0) return std::vector<core::NoteHit>{};
    const std::size_t dimension = query.size();
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectNotesSearch);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "similar_notes", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, model);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(dimension));
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 4, static_cast<std::int64_t>(core::kNoteSearchCandidates));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "similar_notes", trace_id));

    std::vector<core::NoteHit> hits;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const auto vector =
            decode_vector(sqlite3_column_blob(stmt.get(), 3), sqlite3_column_bytes(stmt.get(), 3), dimension);
        if (!vector) continue;
        const auto score = cosine(query, *vector);
        if (!score) continue;
        core::NoteHit hit;
        hit.note.id = sqlite3_column_int64(stmt.get(), 0);
        hit.note.text = column_text(stmt.get(), 1);
        hit.score = static_cast<float>(*score);
        hits.push_back(std::move(hit));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "similar_notes", trace_id));
    std::ranges::sort(hits,
                      [](const core::NoteHit& left, const core::NoteHit& right) { return left.score > right.score; });
    if (hits.size() > limit) hits.resize(limit);
    return hits;
}

} // namespace aw::smlq_sfw::infra::storage
