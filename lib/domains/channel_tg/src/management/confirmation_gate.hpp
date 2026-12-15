/** @file confirmation_gate.hpp ConfirmationGate — the owner command, its second confirmation, its idempotency key and
    its audit row, in the one place every management operation goes through */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_MANAGEMENT_CONFIRMATION_GATE_HPP
#define CHANNEL_TG_SRC_MANAGEMENT_CONFIRMATION_GATE_HPP

#include "limits/outbound_limiter.hpp"

#include "core/channel/management.hpp"
#include "core/storage/audit_store.hpp"
#include "core/telemetry/itelemetry.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace aw::smlq_sfw::channel_tg {

/* How many characters a command's idempotency key may have. A key is the command's own bounded token — the owner's
   message id, a tool call's id — never its text, so the bound is a shape check as much as a size one. Pinned by
   `channel_tg: a management call with a malformed key or target is refused before the store` and docs/MEMORY.md. */
inline constexpr std::size_t kMaxIdempotencyKey = 128;

/* What an operation's own answer may carry beyond the command path's status: a download's file and its bytes, and
   nothing for every operation whose effect is Telegram's. It rides in the answer the gate builds; a status, a code and a
   confirmation are the gate's own. */
using management_answer = std::optional<core::DownloadedMedia>;

/* The operation itself, once the gate admitted it: the one bounded TDLib request the method that owns the operation
   builds, and — for the one operation that answers with something — what it fetched. An error is audited as a failed
   operation, answered with its code and never retried here. */
using management_action =
    std::function<aw::tpl::threading::tasks::Task<std::expected<management_answer, core::Error>>()>;

/* The channel's own throttle for one operation (RULE-ACCESS-08): the flood pause, the method's budget and the quota of
   the chat the operation names (0 for one that names none). Empty means unthrottled, which only a test passes — the
   channel always hands over `OutboundLimiter::allow_management`. */
using throttle_fn = std::function<std::optional<Refusal>(core::ManagementOp, core::ChatId)>;

/* The one path a management operation takes, in this order: the owner check, the idempotency key's recorded outcome, the
   channel's throttle, the confirmation (open on the first call, consumed on the second), the audit claim, the operation,
   and its outcome written into the claimed row. Nothing runs before the owner check, and nothing destructive runs before the claim: a process
   that died between the claim and the outcome leaves a `pending` row, so a retry is refused instead of repeating a call
   that may already have happened (RULE-ACCESS-08).
   The clock and the nonce's source are injected, so a test expires a nonce without waiting and reads the nonce it will
   type back; the audit store is the `core` seam, never a connection. */
class ConfirmationGate {
public:
    ConfirmationGate(std::shared_ptr<core::IAuditStore> store, core::UserId owner,
                     std::shared_ptr<core::ITelemetry> telemetry, std::function<core::Timestamp()> now,
                     std::function<core::TraceId()> new_nonce, throttle_fn throttle);
    ConfirmationGate(const ConfirmationGate&) = delete;
    ConfirmationGate& operator=(const ConfirmationGate&) = delete;

    /* Answers the one command, in the order above. A store failure never fails silently: the operation is answered
       `failed` with the store's code, and a destructive one does not run past a claim it could not make. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<core::ManagementResponse> run(core::ManagementCommand call,
                                                                                management_action action);

    /* The open confirmation this owner has in this chat, with no nonce in the answer: the turn checkpoint only needs to
       know that an explicit answer has something to resume. A non-owner and another chat see none; expiry is decided
       against this gate's wall clock. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::optional<core::PendingConfirmationView>, core::Error>>
    pending(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id);

    /* Removes that confirmation; true when one was there. Nothing runs and no audit row is claimed. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<bool, core::Error>>
    cancel(core::TraceId trace_id, core::UserId actor, core::ChatId chat_id);

private:
    /* The key already has a row: its outcome answers for the operation, with no second run and no counter moved. A
       `pending` row is one whose process did not finish, so its operation is refused rather than repeated. */
    [[nodiscard]] static core::ManagementResponse replay(const core::TraceId& trace_id, const core::AuditRecord& row);

    /* The store refused a step: the operation is answered failed with its code, and the counter says so once. */
    [[nodiscard]] core::ManagementResponse unresolved(const core::ManagementCommand& call, const core::Error& error);

    std::shared_ptr<core::IAuditStore> store_;
    core::UserId owner_ = 0;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::function<core::Timestamp()> now_;
    std::function<core::TraceId()> new_nonce_;
    throttle_fn throttle_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_MANAGEMENT_CONFIRMATION_GATE_HPP
