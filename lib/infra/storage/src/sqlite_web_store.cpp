/** @file sqlite_web_store.cpp The web half of SqliteMemoryStore: the document insert that is its own dedup lookup, and
    the newest-first read the prompt falls back on */

/* Split from sqlite_memory_store.cpp for the 500-line ceiling, as the note half was: a fetched document is its own
   table with its own contract, and the class is still one object over one connection and one mutex. */

#include "sqlite_memory_store.hpp"

#include "sqlite_statement.hpp"
#include "storage_time.hpp"

#include "sha256/sha256.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::storage {

namespace {

/* One statement is the lookup and the insert, so a second writer cannot slip a row of the same address between them:
   the row lands only when no row of that canonical-address hash was fetched at or after the cutoff — the window
   `web.dedup_minutes` names, on the poll's clock — and none of that address holds the same excerpt. The `OR` is the
   whole rule: the window bounds how often a page that changes on every fetch is stored again, and the excerpt
   comparison keeps an unchanged document one row whatever its age. `sqlite3_changes` tells the repeat from the
   stored document. */
constexpr const char* kInsertWebDocument =
    "INSERT INTO web_documents (url_hash, source_url, title, excerpt, fetched_at) "
    "SELECT ?, ?, ?, ?, ? WHERE NOT EXISTS ("
    "SELECT 1 FROM web_documents WHERE url_hash = ? AND (fetched_at >= ? OR excerpt = ?))";
constexpr const char* kSelectRecentWebDocuments =
    "SELECT source_url, title, excerpt, fetched_at FROM web_documents ORDER BY fetched_at DESC, id DESC LIMIT ?";

} // namespace

aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
SqliteMemoryStore::save_web_document(core::TraceId trace_id, core::web::ContentDocument document,
                                     core::Timestamp dedup_cutoff) {
    auto result = save_web_document_now(trace_id, document, dedup_cutoff);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<bool, core::Error> SqliteMemoryStore::save_web_document_now(const core::TraceId& trace_id,
                                                                          const core::web::ContentDocument& document,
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
    return sqlite3_changes(db_) != 0;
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

} // namespace aw::smlq_sfw::infra::storage
