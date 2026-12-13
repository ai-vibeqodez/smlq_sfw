/** @file sqlite_attitude_store.cpp The contact-attitude half of SqliteMemoryStore: one chat's standing, read back and
    replaced */

/* Split from sqlite_memory_store.cpp for the 500-line ceiling, as the mood half was: the row is its own table with its
   own contract, and the class is still one object over one connection and one mutex. */

#include "sqlite_memory_store.hpp"

#include "sqlite_statement.hpp"
#include "storage_time.hpp"

#include <sqlite3.h>

#include <optional>

namespace aw::smlq_sfw::infra::storage {

namespace {

/* `chat_id` is the key, so the upsert replaces the chat's one row: a write never appends, and the three columns move
   together with the instant the engine wrote them. */
constexpr const char* kSelectAttitude =
    "SELECT chat_id, closeness, trust, updated_at FROM contact_attitude WHERE chat_id = ?";
constexpr const char* kUpsertAttitude = "INSERT INTO contact_attitude (chat_id, closeness, trust, updated_at) "
                                        "VALUES (?, ?, ?, ?) ON CONFLICT(chat_id) DO UPDATE SET "
                                        "closeness = excluded.closeness, trust = excluded.trust, "
                                        "updated_at = excluded.updated_at";

} // namespace

aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AttitudeRecord>, core::Error>>
SqliteMemoryStore::attitude(core::TraceId trace_id, core::ChatId chat_id) {
    auto result = attitude_now(trace_id, chat_id);
    telemetry_->memory_read(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

/* A chat with no row is an empty optional — the ordinary first message, and the baseline a stranger is — and a row
   whose `updated_at` is not the store's form is the schema error every table answers with, never a guessed instant.
   The numbers are answered as stored: Brain owns their bounds. */
std::expected<std::optional<core::AttitudeRecord>, core::Error>
SqliteMemoryStore::attitude_now(const core::TraceId& trace_id, core::ChatId chat_id) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectAttitude);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "contact_attitude", trace_id));
    int rc = bind_i64(stmt.get(), 1, chat_id);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "contact_attitude", trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::optional<core::AttitudeRecord>{};
    if (rc != SQLITE_ROW) return std::unexpected(failure(rc, "contact_attitude", trace_id));

    core::AttitudeRecord loaded;
    loaded.chat_id = sqlite3_column_int64(stmt.get(), 0);
    loaded.closeness = sqlite3_column_double(stmt.get(), 1);
    loaded.trust = sqlite3_column_double(stmt.get(), 2);
    const auto updated = parse_timestamp(column_text(stmt.get(), 3));
    if (!updated) {
        return std::unexpected(report(core::ErrorCode::memory_schema_error, core::SqliteErrorKind::schema,
                                      "contact_attitude: stored updated_at is not the store's ISO-8601 form",
                                      trace_id));
    }
    loaded.updated_at = *updated;
    return loaded;
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteMemoryStore::save_attitude(core::TraceId trace_id, core::AttitudeRecord record) {
    auto result = save_attitude_now(trace_id, record);
    telemetry_->memory_save(result ? core::MemoryStatus::ok : core::MemoryStatus::error);
    co_return result;
}

std::expected<void, core::Error> SqliteMemoryStore::save_attitude_now(const core::TraceId& trace_id,
                                                                      const core::AttitudeRecord& record) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kUpsertAttitude);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "save_attitude", trace_id));
    int rc = bind_i64(stmt.get(), 1, record.chat_id);
    if (rc == SQLITE_OK) rc = sqlite3_bind_double(stmt.get(), 2, record.closeness);
    if (rc == SQLITE_OK) rc = sqlite3_bind_double(stmt.get(), 3, record.trust);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 4, format_timestamp(record.updated_at));
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "save_attitude", trace_id));
    if (const int step = sqlite3_step(stmt.get()); step != SQLITE_DONE) {
        return std::unexpected(failure(step, "save_attitude", trace_id));
    }
    return {};
}

} // namespace aw::smlq_sfw::infra::storage
