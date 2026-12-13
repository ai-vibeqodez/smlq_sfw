/** @file sqlite_web_store.cpp The web half of SqliteMemoryStore: the document insert that is its own dedup lookup, the
    newest-first read the prompt falls back on, the chunks a document is split into with their vectors, and the cosine
    search a turn retrieves them by */

/* Split from sqlite_memory_store.cpp for the 500-line ceiling, as the note half was: a fetched document is its own
   table with its own contract, and the class is still one object over one connection and one mutex. */

#include "sqlite_memory_store.hpp"

#include "sqlite_statement.hpp"
#include "sqlite_vector.hpp"
#include "storage_time.hpp"

#include "sha256/sha256.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::storage {

namespace {

/* One statement is the lookup and the insert, so a second writer cannot slip a row of the same address between them:
   the row lands only when no row of that canonical-address hash was fetched at or after the cutoff — the window
   `web.dedup_minutes` names, on the poll's clock — and none of that address holds the same excerpt. The `OR` is the
   whole rule: the window bounds how often a page that changes on every fetch is stored again, and the excerpt
   comparison keeps an unchanged document one row whatever its age. `sqlite3_changes` tells the repeat from the
   stored document, and `sqlite3_last_insert_rowid` names the row the chunks go under. */
constexpr const char* kInsertWebDocument =
    "INSERT INTO web_documents (url_hash, source_url, title, excerpt, fetched_at) "
    "SELECT ?, ?, ?, ?, ? WHERE NOT EXISTS ("
    "SELECT 1 FROM web_documents WHERE url_hash = ? AND (fetched_at >= ? OR excerpt = ?))";
constexpr const char* kSelectRecentWebDocuments =
    "SELECT source_url, title, excerpt, fetched_at FROM web_documents ORDER BY fetched_at DESC, id DESC LIMIT ?";
constexpr const char* kInsertWebChunk =
    "INSERT INTO web_chunks (document_id, chunk_index, text, created_at) VALUES (?, ?, ?, "
    "strftime('%Y-%m-%dT%H:%M:%SZ','now'))";
constexpr const char* kUpsertWebChunkEmbedding =
    "INSERT INTO web_chunk_embeddings (chunk_id, model, dimension, vector, created_at) VALUES (?, ?, ?, ?, "
    "strftime('%Y-%m-%dT%H:%M:%SZ','now')) "
    "ON CONFLICT(chunk_id) DO UPDATE SET model = excluded.model, dimension = excluded.dimension, "
    "vector = excluded.vector, created_at = excluded.created_at";
/* The join filters by model and dimension first, so the LIMIT counts comparable chunks; the window is the newest
   chunks by the store's own clock and the row id that breaks a tie inside one second. */
constexpr const char* kSelectWebChunksSearch =
    "SELECT c.id, c.text, d.source_url, d.title, e.dimension, e.vector "
    "FROM web_chunks c JOIN web_documents d ON d.id = c.document_id JOIN web_chunk_embeddings e ON e.chunk_id = c.id "
    "WHERE e.model = ? AND e.dimension = ? ORDER BY c.created_at DESC, c.id DESC LIMIT ?";

} // namespace

aw::tpl::threading::tasks::Task<std::expected<std::optional<std::int64_t>, core::Error>>
SqliteMemoryStore::save_web_document(core::TraceId trace_id, core::web::ContentDocument document,
                                     core::Timestamp dedup_cutoff) {
    auto result = save_web_document_now(trace_id, document, dedup_cutoff);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<std::optional<std::int64_t>, core::Error>
SqliteMemoryStore::save_web_document_now(const core::TraceId& trace_id, const core::web::ContentDocument& document,
                                         core::Timestamp dedup_cutoff) {
    const std::string hash = shared::sha256_hex(document.canonical_url);
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kInsertWebDocument);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save_web_document", trace_id));
    int rc = bind_text(stmt.get(), 1, hash);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, document.source_url);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 3, document.title);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 4, document.excerpt);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 5, format_timestamp(document.fetched_at));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 6, hash);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 7, format_timestamp(dedup_cutoff));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 8, document.excerpt);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save_web_document", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "save_web_document", trace_id));
    if (sqlite3_changes(db_) == 0) return std::nullopt;
    return sqlite3_last_insert_rowid(db_);
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
SqliteMemoryStore::recent_web_documents(core::TraceId trace_id, std::size_t limit) {
    auto result = recent_web_documents_now(trace_id, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* The canonical address is not read back: it is kept hashed, as the dedup key, and the source address is the
   provenance a reader shows. A date this store did not write is the schema error every read here answers. */
std::expected<std::vector<core::web::ContentDocument>, core::Error>
SqliteMemoryStore::recent_web_documents_now(const core::TraceId& trace_id, std::size_t limit) {
    if (limit == 0) return std::vector<core::web::ContentDocument>{};
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectRecentWebDocuments);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "recent_web_documents", trace_id));
    int rc = bind_i64(stmt.get(), 1, static_cast<std::int64_t>(limit));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "recent_web_documents", trace_id));

    std::vector<core::web::ContentDocument> rows;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        core::web::ContentDocument document;
        document.source_url = column_text(stmt.get(), 0);
        document.title = column_text(stmt.get(), 1);
        document.excerpt = column_text(stmt.get(), 2);
        const auto fetched = parse_timestamp(column_text(stmt.get(), 3));
        if (!fetched) {
            return std::unexpected(report(core::ErrorCode::memory_schema_error, core::SqliteErrorKind::schema,
                                          "recent_web_documents: stored fetched_at is not the store's ISO-8601 form",
                                          trace_id));
        }
        document.fetched_at = *fetched;
        rows.push_back(std::move(document));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "recent_web_documents", trace_id));
    return rows;
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<std::int64_t>, core::Error>>
SqliteMemoryStore::save_web_chunks(core::TraceId trace_id, std::int64_t document_id, std::vector<std::string> chunks) {
    auto result = save_web_chunks_now(trace_id, document_id, chunks);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* One transaction over the whole list, so a reader never sees a document with half its chunks; a failed insert rolls
   the list back whole. `created_at` is SQLite's own UTC clock, so no caller needs one. */
std::expected<std::vector<std::int64_t>, core::Error>
SqliteMemoryStore::save_web_chunks_now(const core::TraceId& trace_id, std::int64_t document_id,
                                       const std::vector<std::string>& chunks) {
    if (chunks.empty()) return std::vector<std::int64_t>{};
    std::scoped_lock lock(mutex_);
    if (const int rc = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr); rc != SQLITE_OK) {
        return std::unexpected(failure(rc, "save_web_chunks", trace_id));
    }
    /* The Error is built before the rollback, because the rollback replaces SQLite's message. */
    const auto reject = [this, &trace_id](int rc) {
        const auto error = failure(rc, "save_web_chunks", trace_id);
        (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return std::unexpected(error);
    };
    std::vector<std::int64_t> ids;
    ids.reserve(chunks.size());
    for (std::size_t index = 0; index < chunks.size(); ++index) {
        Statement row(db_, kInsertWebChunk);
        if (row.rc() != SQLITE_OK) return reject(row.rc());
        int rc = bind_i64(row.get(), 1, document_id);
        if (rc == SQLITE_OK) rc = bind_i64(row.get(), 2, static_cast<std::int64_t>(index));
        if (rc == SQLITE_OK) rc = bind_text(row.get(), 3, chunks.at(index));
        if (rc != SQLITE_OK) return reject(rc);
        if (const int step = sqlite3_step(row.get()); step != SQLITE_DONE) return reject(step);
        ids.push_back(sqlite3_last_insert_rowid(db_));
    }
    if (const int rc = sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr); rc != SQLITE_OK) {
        const auto error = failure(rc, "save_web_chunks", trace_id);
        (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return std::unexpected(error);
    }
    return ids;
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteMemoryStore::save_web_chunk_embedding(core::TraceId trace_id, std::int64_t chunk_id, std::string model,
                                            std::vector<float> vector) {
    auto result = save_web_chunk_embedding_now(trace_id, chunk_id, model, vector);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::save_web_chunk_embedding_now(const core::TraceId& trace_id,
                                                                                 std::int64_t chunk_id,
                                                                                 const std::string& model,
                                                                                 const std::vector<float>& vector) {
    std::scoped_lock lock(mutex_);
    const auto bytes = encode_vector(vector);
    if (!bytes) {
        return std::unexpected(report(core::ErrorCode::storage_query_fail, core::SqliteErrorKind::query,
                                      "save_web_chunk_embedding: the vector is too large for one BLOB", trace_id));
    }
    Statement stmt(db_, kUpsertWebChunkEmbedding);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save_web_chunk_embedding", trace_id));
    int rc = bind_i64(stmt.get(), 1, chunk_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, model);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(vector.size()));
    if (rc == SQLITE_OK) rc = bind_blob(stmt.get(), 4, *bytes);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save_web_chunk_embedding", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "save_web_chunk_embedding", trace_id));
    return {};
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::WebChunkHit>, core::Error>>
SqliteMemoryStore::search_web_chunks(core::TraceId trace_id, std::string model, std::vector<float> query,
                                     std::size_t limit) {
    auto result = search_web_chunks_now(trace_id, model, query, limit);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* ponytail: a 2,000-chunk cosine scan in the application per turn — a vector extension when the scan binds */
std::expected<std::vector<core::WebChunkHit>, core::Error>
SqliteMemoryStore::search_web_chunks_now(const core::TraceId& trace_id, const std::string& model,
                                         const std::vector<float>& query, std::size_t limit) {
    if (query.empty() || limit == 0) return std::vector<core::WebChunkHit>{};
    const std::size_t dimension = query.size();
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectWebChunksSearch);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "search_web_chunks", trace_id));
    int rc = bind_text(stmt.get(), 1, model);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, static_cast<std::int64_t>(dimension));
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, static_cast<std::int64_t>(core::kWebSearchCandidates));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "search_web_chunks", trace_id));

    std::vector<core::WebChunkHit> hits;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const auto vector =
            decode_vector(sqlite3_column_blob(stmt.get(), 5), sqlite3_column_bytes(stmt.get(), 5), dimension);
        if (!vector) continue;
        const auto score = cosine(query, *vector);
        if (!score) continue;
        core::WebChunkHit hit;
        hit.text = column_text(stmt.get(), 1);
        hit.source_url = column_text(stmt.get(), 2);
        hit.title = column_text(stmt.get(), 3);
        hit.score = static_cast<float>(*score);
        hits.push_back(std::move(hit));
    }
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "search_web_chunks", trace_id));
    std::ranges::sort(
        hits, [](const core::WebChunkHit& left, const core::WebChunkHit& right) { return left.score > right.score; });
    if (hits.size() > limit) hits.resize(limit);
    return hits;
}

} // namespace aw::smlq_sfw::infra::storage
