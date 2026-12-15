/** @file sqlite_audit_store.hpp SqliteAuditStore: IAuditStore over one SQLite connection, serialised by a mutex */

#ifndef STORAGE_SQLITE_AUDIT_STORE_HPP
#define STORAGE_SQLITE_AUDIT_STORE_HPP

#include "core/storage/audit_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <sqlite3.h>

#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::storage {

/* One connection of the management audit, one statement at a time — the same shape and the same mutex reason as
   `SqliteDeferredTurnStore`: SQLite serialises writers itself, and the mutex keeps one writer transaction open at a
   time in this process. A call is synchronous inside a coroutine, bounded by the 5 s `busy_timeout` the opener sets. */
class SqliteAuditStore final : public core::IAuditStore {
public:
    /* Takes ownership of an opened, migrated connection. */
    SqliteAuditStore(sqlite3* db, std::shared_ptr<core::ITelemetry> telemetry);
    ~SqliteAuditStore() override;
    SqliteAuditStore(const SqliteAuditStore&) = delete;
    SqliteAuditStore& operator=(const SqliteAuditStore&) = delete;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::size_t, core::Error>>
    open(core::PendingConfirmation confirmation) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    consume(core::TraceId trace_id, std::string_view nonce, core::UserId actor, core::ChatId chat_id,
            core::ManagementOp op, core::ManagementTarget target, core::Timestamp now) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::PendingConfirmation>, core::Error>>
    pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AuditRecord>, core::Error>>
    find(core::TraceId trace_id, std::string_view idempotency_key) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::optional<core::AuditRecord>, core::Error>>
    claim(core::AuditRecord record) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>>
    finish(core::TraceId trace_id, std::string_view idempotency_key, core::AuditStatus status,
           std::string code) override;

private:
    std::expected<std::size_t, core::Error> open_now(const core::PendingConfirmation& confirmation);
    std::expected<bool, core::Error> consume_now(const core::TraceId& trace_id, std::string_view nonce,
                                                 core::UserId actor, core::ChatId chat_id, core::ManagementOp op,
                                                 core::ManagementTarget target, core::Timestamp now);
    std::expected<std::optional<core::PendingConfirmation>, core::Error>
    pending_now(const core::TraceId& trace_id, core::UserId actor, core::ChatId chat_id);
    std::expected<bool, core::Error> cancel_now(const core::TraceId& trace_id, core::UserId actor,
                                                core::ChatId chat_id);
    std::expected<std::optional<core::AuditRecord>, core::Error> find_now(const core::TraceId& trace_id,
                                                                          std::string_view idempotency_key);
    std::expected<std::optional<core::AuditRecord>, core::Error> claim_now(const core::TraceId& trace_id,
                                                                           const core::AuditRecord& record);
    std::expected<void, core::Error> finish_now(const core::TraceId& trace_id, std::string_view idempotency_key,
                                                core::AuditStatus status, std::string_view code);
    /* The row a prepared lookup answers, or nothing when it answers none. `find` and `claim` share it: a claim that
       found the key reads the row under the lock it already holds, where a second lock would deadlock. */
    std::expected<std::optional<core::AuditRecord>, core::Error> read_row(sqlite3_stmt* stmt,
                                                                          const core::TraceId& trace_id);
    /* The one pending row a prepared lookup answers, parsed into the core value; a row this build cannot read is a
       schema error. */
    std::expected<std::optional<core::PendingConfirmation>, core::Error> read_pending(sqlite3_stmt* stmt,
                                                                                      const core::TraceId& trace_id);

    /* The one place a SQLite failure becomes a `core::Error`: it logs the line and counts `sqlite_errors_total`. The
       caller still reports the operation's own outcome. */
    [[nodiscard]] core::Error failure(int rc, std::string_view what, const core::TraceId& trace_id);

    /* A row this store did not write — a timestamp or an enum it cannot read. */
    [[nodiscard]] core::Error malformed(std::string message, const core::TraceId& trace_id);

    sqlite3* db_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::mutex mutex_;
};

} // namespace aw::smlq_sfw::infra::storage

#endif // STORAGE_SQLITE_AUDIT_STORE_HPP
