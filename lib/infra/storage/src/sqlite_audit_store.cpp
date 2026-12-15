/** @file sqlite_audit_store.cpp The IAuditStore over SQLite: the claim, the finish, the lookup, the confirmation's
    opening, consumption and sweep, and the factory that opens the file's one connection */

/* Every statement runs under one mutex on the calling coroutine's thread: a local file's write is microseconds, and a
   busy database is bounded by the factory's 5 s busy timeout. */
/* ponytail: a busy wait blocks a pool thread — a storage thread if it ever starves the pool. */

#include "sqlite_audit_store.hpp"

#include "database.hpp"
#include "sqlite_statement.hpp"
#include "storage_time.hpp"

#include "storage/audit_store.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <sqlite3.h>

#include <array>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::storage {

namespace {

/* A claim writes the row the operation keeps, so the outcome columns start empty and the status is `pending` until
   `finish` writes them: the conflict clause turns a retry into a read, never a second row. */
constexpr const char* kClaim =
    "INSERT INTO management_audit (trace_id, actor_user_id, operation, target_type, target_id, confirmation_id, "
    "idempotency_key, status, code, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, 'pending', '', ?) "
    "ON CONFLICT(idempotency_key) DO NOTHING";
constexpr const char* kFinish = "UPDATE management_audit SET status = ?, code = ? WHERE idempotency_key = ?";
constexpr const char* kSelectRow =
    "SELECT trace_id, actor_user_id, operation, target_type, target_id, confirmation_id, idempotency_key, status, "
    "code, created_at FROM management_audit WHERE idempotency_key = ?";
/* expires_at is TEXT in the fixed-width form, so a text comparison is the chronological one. */
constexpr const char* kInsertConfirmation =
    "INSERT INTO pending_confirmations (nonce, trace_id, actor_user_id, operation, target_type, target_id, expires_at, "
    "created_at, chat_id, idempotency_key) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";
constexpr const char* kSweepConfirmations = "DELETE FROM pending_confirmations WHERE expires_at <= ?";
constexpr const char* kConsumeConfirmation =
    "DELETE FROM pending_confirmations WHERE nonce = ? AND actor_user_id = ? AND chat_id = ? AND operation = ? AND "
    "target_type = ? AND target_id = ? AND expires_at > ?";
constexpr const char* kSelectPending =
    "SELECT nonce, trace_id, actor_user_id, operation, target_type, target_id, expires_at, created_at, chat_id, "
    "idempotency_key FROM pending_confirmations WHERE actor_user_id = ? AND chat_id = ? ORDER BY created_at DESC "
    "LIMIT 1";
constexpr const char* kCancelConfirmations =
    "DELETE FROM pending_confirmations WHERE actor_user_id = ? AND chat_id = ?";

std::optional<core::ManagementOp> operation_of(std::string_view name) {
    /* Every operation the build has, from core's own list: a row of any operation reads back, so a retried key answers
       from its record whoever wrote it. */
    for (const auto op : core::kManagementOps) {
        if (core::management_op_name(op) == name) return op;
    }
    return std::nullopt;
}

std::optional<core::ManagementTarget::Kind> kind_of(std::string_view name) {
    for (const auto kind : {core::ManagementTarget::Kind::user, core::ManagementTarget::Kind::chat,
                            core::ManagementTarget::Kind::profile}) {
        if (core::management_target_name(kind) == name) return kind;
    }
    return std::nullopt;
}

std::optional<core::AuditStatus> status_of(std::string_view name) {
    for (const auto status : {core::AuditStatus::pending, core::AuditStatus::applied, core::AuditStatus::failed}) {
        if (core::audit_status_name(status) == name) return status;
    }
    return std::nullopt;
}

} // namespace

SqliteAuditStore::SqliteAuditStore(sqlite3* db, std::shared_ptr<core::ITelemetry> telemetry)
    : db_(db),
      telemetry_(std::move(telemetry)) {}

SqliteAuditStore::~SqliteAuditStore() {
    if (db_ != nullptr) sqlite3_close(db_);
}

aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
SqliteAuditStore::open(core::PendingConfirmation confirmation) {
    co_return open_now(confirmation);
}

aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
SqliteAuditStore::consume(core::TraceId trace_id, std::string_view nonce, core::UserId actor, core::ChatId chat_id,
                          core::ManagementOp op, core::ManagementTarget target, core::Timestamp now) {
    co_return consume_now(trace_id, nonce, actor, chat_id, op, target, now);
}

aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PendingConfirmation>, core::Error>>
SqliteAuditStore::pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) {
    co_return pending_now(trace_id, actor, chat_id);
}

aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
SqliteAuditStore::cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) {
    co_return cancel_now(trace_id, actor, chat_id);
}

aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AuditRecord>, core::Error>>
SqliteAuditStore::find(core::TraceId trace_id, std::string_view idempotency_key) {
    co_return find_now(trace_id, idempotency_key);
}

aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AuditRecord>, core::Error>>
SqliteAuditStore::claim(core::AuditRecord record) {
    co_return claim_now(record.trace_id, record);
}

aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
SqliteAuditStore::finish(core::TraceId trace_id, std::string_view idempotency_key, core::AuditStatus status,
                         std::string code) {
    co_return finish_now(trace_id, idempotency_key, status, code);
}

std::expected<std::size_t, core::Error> SqliteAuditStore::open_now(const core::PendingConfirmation& confirmation) {
    std::scoped_lock lock(mutex_);
    /* The sweep runs first, so an abandoned nonce lives no longer than its expiry plus one second step; both
       statements are this one call's, under this one lock. */
    Statement sweep(db_, kSweepConfirmations);
    if (sweep.rc() != SQLITE_OK)
        return std::unexpected(failure(sweep.rc(), "confirmation sweep", confirmation.trace_id));
    int rc = bind_text(sweep.get(), 1, format_timestamp(confirmation.created_at));
    if (rc == SQLITE_OK) rc = sqlite3_step(sweep.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "confirmation sweep", confirmation.trace_id));
    const auto swept = static_cast<std::size_t>(sqlite3_changes(db_));

    Statement stmt(db_, kInsertConfirmation);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "confirmation open", confirmation.trace_id));
    rc = bind_text(stmt.get(), 1, confirmation.nonce);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, confirmation.trace_id);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, confirmation.actor);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 4, core::management_op_name(confirmation.op));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 5, core::management_target_name(confirmation.target.kind));
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 6, confirmation.target.id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 7, format_timestamp(confirmation.expires_at));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 8, format_timestamp(confirmation.created_at));
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 9, confirmation.chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 10, confirmation.idempotency_key);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "confirmation open", confirmation.trace_id));
    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "confirmation open", confirmation.trace_id));
    return swept;
}

/* One statement deletes the row only while it is still open, so a nonce is consumed once even when two callers race:
   SQLite answers the second with zero changed rows. */
std::expected<bool, core::Error> SqliteAuditStore::consume_now(const core::TraceId& trace_id, std::string_view nonce,
                                                               core::UserId actor, core::ChatId chat_id,
                                                               core::ManagementOp op, core::ManagementTarget target,
                                                               core::Timestamp now) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kConsumeConfirmation);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "confirmation consume", trace_id));
    /* The nonce and the step it was issued for are one predicate: a nonce cannot confirm another owner's, chat's,
       operation's or target's call, and the expiry is compared as the fixed-width text the row holds. */
    int rc = bind_text(stmt.get(), 1, nonce);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, actor);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 3, chat_id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 4, core::management_op_name(op));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 5, core::management_target_name(target.kind));
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 6, target.id);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 7, format_timestamp(now));
    if (rc == SQLITE_OK) rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "confirmation consume", trace_id));
    return sqlite3_changes(db_) > 0;
}

std::expected<std::optional<core::PendingConfirmation>, core::Error>
SqliteAuditStore::pending_now(const core::TraceId& trace_id, core::UserId actor, core::ChatId chat_id) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectPending);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "confirmation pending", trace_id));
    int rc = bind_i64(stmt.get(), 1, actor);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, chat_id);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "confirmation pending", trace_id));
    return read_pending(stmt.get(), trace_id);
}

std::expected<bool, core::Error> SqliteAuditStore::cancel_now(const core::TraceId& trace_id, core::UserId actor,
                                                              core::ChatId chat_id) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kCancelConfirmations);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "confirmation cancel", trace_id));
    int rc = bind_i64(stmt.get(), 1, actor);
    if (rc == SQLITE_OK) rc = bind_i64(stmt.get(), 2, chat_id);
    if (rc == SQLITE_OK) rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "confirmation cancel", trace_id));
    return sqlite3_changes(db_) > 0;
}

std::expected<std::optional<core::AuditRecord>, core::Error>
SqliteAuditStore::find_now(const core::TraceId& trace_id, std::string_view idempotency_key) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kSelectRow);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "audit find", trace_id));
    if (const int rc = bind_text(stmt.get(), 1, idempotency_key); rc != SQLITE_OK) {
        return std::unexpected(failure(rc, "audit find", trace_id));
    }
    return read_row(stmt.get(), trace_id);
}

std::expected<std::optional<core::AuditRecord>, core::Error>
SqliteAuditStore::claim_now(const core::TraceId& trace_id, const core::AuditRecord& record) {
    std::scoped_lock lock(mutex_);
    Statement claim(db_, kClaim);
    if (claim.rc() != SQLITE_OK) return std::unexpected(failure(claim.rc(), "audit claim", trace_id));
    int rc = bind_text(claim.get(), 1, record.trace_id);
    if (rc == SQLITE_OK) rc = bind_i64(claim.get(), 2, record.actor);
    if (rc == SQLITE_OK) rc = bind_text(claim.get(), 3, core::management_op_name(record.op));
    if (rc == SQLITE_OK) rc = bind_text(claim.get(), 4, core::management_target_name(record.target.kind));
    if (rc == SQLITE_OK) rc = bind_i64(claim.get(), 5, record.target.id);
    if (rc == SQLITE_OK) rc = bind_text(claim.get(), 6, record.confirmation_id);
    if (rc == SQLITE_OK) rc = bind_text(claim.get(), 7, record.idempotency_key);
    if (rc == SQLITE_OK) rc = bind_text(claim.get(), 8, format_timestamp(record.at));
    if (rc == SQLITE_OK) rc = sqlite3_step(claim.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "audit claim", trace_id));
    if (sqlite3_changes(db_) > 0) return std::optional<core::AuditRecord>{};

    /* The key was already there: the row the first claim wrote is the answer, read under the lock this call holds. */
    Statement stmt(db_, kSelectRow);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "audit claim", trace_id));
    rc = bind_text(stmt.get(), 1, record.idempotency_key);
    if (rc != SQLITE_OK) return std::unexpected(failure(rc, "audit claim", trace_id));
    return read_row(stmt.get(), trace_id);
}

std::expected<void, core::Error> SqliteAuditStore::finish_now(const core::TraceId& trace_id,
                                                              std::string_view idempotency_key,
                                                              core::AuditStatus status, std::string_view code) {
    std::scoped_lock lock(mutex_);
    Statement stmt(db_, kFinish);
    if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(stmt.rc(), "audit finish", trace_id));
    int rc = bind_text(stmt.get(), 1, core::audit_status_name(status));
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 2, code);
    if (rc == SQLITE_OK) rc = bind_text(stmt.get(), 3, idempotency_key);
    if (rc == SQLITE_OK) rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) return std::unexpected(failure(rc, "audit finish", trace_id));
    if (sqlite3_changes(db_) == 0) {
        return std::unexpected(malformed("audit finish: no claimed row names this operation's key", trace_id));
    }
    return {};
}

std::expected<std::optional<core::PendingConfirmation>, core::Error>
SqliteAuditStore::read_pending(sqlite3_stmt* stmt, const core::TraceId& trace_id) {
    const int rc = sqlite3_step(stmt);
    if (rc == SQLITE_DONE) return std::optional<core::PendingConfirmation>{};
    if (rc != SQLITE_ROW) return std::unexpected(failure(rc, "confirmation read", trace_id));

    const auto expires = parse_timestamp(column_text(stmt, 6));
    const auto created = parse_timestamp(column_text(stmt, 7));
    const auto operation = operation_of(column_text(stmt, 3));
    const auto kind = kind_of(column_text(stmt, 4));
    if (!expires || !created || !operation || !kind) {
        return std::unexpected(
            malformed("confirmation read: a stored enum or timestamp is not the store's form", trace_id));
    }
    core::PendingConfirmation row;
    row.nonce = column_text(stmt, 0);
    row.trace_id = column_text(stmt, 1);
    row.actor = sqlite3_column_int64(stmt, 2);
    row.op = *operation;
    row.target.kind = *kind;
    row.target.id = sqlite3_column_int64(stmt, 5);
    row.expires_at = *expires;
    row.created_at = *created;
    row.chat_id = sqlite3_column_int64(stmt, 8);
    row.idempotency_key = column_text(stmt, 9);
    return std::optional<core::PendingConfirmation>{std::move(row)};
}

std::expected<std::optional<core::AuditRecord>, core::Error> SqliteAuditStore::read_row(sqlite3_stmt* stmt,
                                                                                        const core::TraceId& trace_id) {
    const int rc = sqlite3_step(stmt);
    if (rc == SQLITE_DONE) return std::optional<core::AuditRecord>{};
    if (rc != SQLITE_ROW) return std::unexpected(failure(rc, "audit read", trace_id));

    const auto at = parse_timestamp(column_text(stmt, 9));
    const auto operation = operation_of(column_text(stmt, 2));
    const auto kind = kind_of(column_text(stmt, 3));
    const auto status = status_of(column_text(stmt, 7));
    if (!at || !operation || !kind || !status) {
        return std::unexpected(malformed("audit read: a stored enum or timestamp is not the store's form", trace_id));
    }
    core::AuditRecord row;
    row.trace_id = column_text(stmt, 0);
    row.actor = sqlite3_column_int64(stmt, 1);
    row.op = *operation;
    row.target.kind = *kind;
    row.target.id = sqlite3_column_int64(stmt, 4);
    row.confirmation_id = column_text(stmt, 5);
    row.idempotency_key = column_text(stmt, 6);
    row.status = *status;
    row.code = column_text(stmt, 8);
    row.at = *at;
    return std::optional<core::AuditRecord>{std::move(row)};
}

core::Error SqliteAuditStore::failure(int rc, std::string_view what, const core::TraceId& trace_id) {
    const core::Error error{core::ErrorCode::management_store_failed,
                            fmt::format("{}: {} (sqlite {})", what, sqlite3_errmsg(db_), rc), trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(error.code),
               error.code_name());
    telemetry_->sqlite_error(core::SqliteErrorKind::query);
    return error;
}

core::Error SqliteAuditStore::malformed(std::string message, const core::TraceId& trace_id) {
    const core::Error error{core::ErrorCode::memory_schema_error, std::move(message), trace_id};
    tel::Error("storage: {} trace_id={} code={} ({})", error.message, trace_id, static_cast<int>(error.code),
               error.code_name());
    telemetry_->sqlite_error(core::SqliteErrorKind::schema);
    return error;
}

std::expected<std::shared_ptr<core::IAuditStore>, core::Error>
create_audit_store(std::string_view db_path, std::shared_ptr<core::ITelemetry> telemetry) {
    auto db = open_database(db_path, *telemetry);
    if (!db) return std::unexpected(std::move(db.error()));
    return std::shared_ptr<core::IAuditStore>(new SqliteAuditStore(*db, std::move(telemetry)));
}

} // namespace aw::smlq_sfw::infra::storage
