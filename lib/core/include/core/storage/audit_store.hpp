/** @file audit_store.hpp IAuditStore — one management operation's audit row and its one open confirmation, behind the
    channel's only database seam */

#ifndef CORE_STORAGE_AUDIT_STORE_HPP
#define CORE_STORAGE_AUDIT_STORE_HPP

/* A management operation's trail and its confirmations are rows in the one SQLite database (docs/MEMORY.md § Schema),
   not Telegram state: `channel_tg` asks this seam and never touches `IMemoryStore`. The row survives a restart, which
   is what makes an at-least-once retry safe for a destructive operation — the claim is already there.

   The claim is the whole idea: a call claims its idempotency key before anything runs, and a key that already names a
   row is never run again — `pending` means a process claimed the operation and did not finish, so its outcome is
   unknown and the operation is refused rather than repeated. A refused or denied call claims nothing, so the owner's
   next attempt with the same key can still run. */

#include "core/channel/management.hpp"
#include "core/error.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::core {

/* What a stored row has become: `pending` from the claim until the operation answers, then the outcome. Only the
   operations that reached an action are rows — a denied, refused or unconfirmed call is a metric and a log line, and
   so is a call that never claimed its key. */
enum class AuditStatus : std::uint8_t { pending, applied, failed };

/* The one spelling of each stored status, for the `status` column and a read-back row's check. */
[[nodiscard]] constexpr std::string_view audit_status_name(AuditStatus status) noexcept {
    switch (status) {
    case AuditStatus::pending:
        return "pending";
    case AuditStatus::applied:
        return "applied";
    case AuditStatus::failed:
        return "failed";
    }
    return "unknown";
}

/* One operation as the audit trail keeps it: the trace, the actor, the operation and its target, the key it was claimed
   under, the confirmation it consumed, the outcome and the `ErrorCode` name when there is one, and the instant it was
   claimed. A phone number, a name and a message's text have no field here, which is the redaction: there is nothing in
   a row for one of them to be written to. */
struct AuditRecord {
    TraceId trace_id;
    UserId actor{};
    ManagementOp op = ManagementOp::add_contact;
    ManagementTarget target;
    std::string idempotency_key;
    /* The nonce the confirmed call consumed; empty for an operation that needs none. */
    std::string confirmation_id;
    AuditStatus status = AuditStatus::pending;
    std::string code;
    /* The caller's clock at the claim, in the store's fixed-width text form, never the store's own: it is what a reader
       compares a pending row's age against. */
    Timestamp at;
};

/* One confirmation waiting for its second call. A nonce is issued to one owner for one operation on one target and
   lives `kConfirmationTtl` from `created_at`; it is deleted by the call that consumes it, and an expired row is swept
   by the next confirmation opened. The trace is the first call's, so the second step and the audit row can be read as
   one command. */
struct PendingConfirmation {
    std::string nonce;
    TraceId trace_id;
    UserId actor{};
    ManagementOp op = ManagementOp::add_contact;
    ManagementTarget target;
    Timestamp expires_at;
    Timestamp created_at;
    /* The chat the asking command came from: the explicit answer must come from the same owner in this chat. */
    ChatId chat_id = 0;
    /* The key the asking call was made under: the resumed operation claims and audits that call's row, not the answer
       turn's own. */
    std::string idempotency_key;
};

/* The management audit's storage, independent of the database behind it. Every method can fail — the store is I/O —
   and answers `std::expected` with `management_store_failed` (a statement that could not run) or `memory_schema_error`
   (a stored value this build did not write), logged at Error before it is returned. */
class IAuditStore {
public:
    IAuditStore() = default;
    virtual ~IAuditStore() = default;
    IAuditStore(const IAuditStore&) = delete;
    IAuditStore& operator=(const IAuditStore&) = delete;

    /* Stores one confirmation, sweeping the expired rows already there first, so an abandoned nonce lives no longer
       than its expiry plus one second step. The answer is how many expired rows that sweep removed — 0 in the ordinary
       case — because a nonce nobody repeats is never consumed: the sweep is the one moment its lapse is observable. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::size_t, Error>>
    open(PendingConfirmation confirmation) = 0;

    /* Consumes the nonce once, and only for the step it was issued for: `true` when it was open, names this owner, this
       chat, this operation and this target, and is gone now; `false` when it was expired, already consumed, never
       issued, or opened for another owner, chat, operation or target. A false is the ordinary refusal — nothing was
       deleted and nothing throws — and it is what keeps a leaked nonce from confirming a different destructive call. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<bool, Error>>
    consume(TraceId trace_id, std::string_view nonce, UserId actor, ChatId chat_id, ManagementOp op,
            ManagementTarget target, Timestamp now) = 0;

    /* The newest open confirmation this owner opened in this chat, expired or not: the gate decides expiry against the
       channel's clock, and the nonce stays inside the channel. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<PendingConfirmation>, Error>>
    pending(TraceId trace_id, UserId actor, ChatId chat_id) = 0;

    /* Removes every pending row this owner opened in this chat; true when one was there. The one cancellation path,
       and nothing runs. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<bool, Error>>
    cancel(TraceId trace_id, UserId actor, ChatId chat_id) = 0;

    /* The row recorded under `idempotency_key`, if any: a retry answers from it instead of running again. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<AuditRecord>, Error>>
    find(TraceId trace_id, std::string_view idempotency_key) = 0;

    /* Claims a key for one operation: nothing when the claim is the caller's, or the row already recorded under that
       key — the caller's retry, whose outcome is the recorded one. A row still `pending` is a claim whose process did
       not finish, and no caller may run its operation again. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<AuditRecord>, Error>>
    claim(AuditRecord record) = 0;

    /* Writes the outcome into a claimed row, in place: the row a key has is the row it keeps, so one operation is one
       row whatever a retry did. A key with no row is a store error — the claim is what creates one. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    finish(TraceId trace_id, std::string_view idempotency_key, AuditStatus status, std::string code) = 0;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_STORAGE_AUDIT_STORE_HPP
