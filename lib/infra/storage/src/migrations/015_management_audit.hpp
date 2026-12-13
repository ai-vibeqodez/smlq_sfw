/** @file 015_management_audit.hpp A management operation's audit row and the one confirmation it waits behind */

#ifndef STORAGE_MIGRATIONS_015_MANAGEMENT_AUDIT_HPP
#define STORAGE_MIGRATIONS_015_MANAGEMENT_AUDIT_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* The two tables of the owner-command path (RULE-ACCESS-08, docs/MEMORY.md § The management audit).
   `management_audit` is one row per operation that reached an action, keyed by the command's idempotency key: the key
   is claimed before the operation runs and the same row is finished after it, so a retry answers from the row instead
   of repeating a destructive call. `status` is the claim's own vocabulary — `pending` until the operation answers —
   and `code` carries the `ErrorCode` name of a failed one. The columns are the ids and the bounded codes only: no
   phone number, name or message text has a column to be written to, and a later phase that adds one adds the redaction
   in the same commit.
   `pending_confirmations` is one open nonce per destructive or privileged call: the nonce is the key, `expires_at` is
   in the store's fixed-width UTC text form (the comparison and the sweep index are the text's), and the row is deleted
   by the call that consumes it or by the next confirmation opened after its expiry. */
inline constexpr Migration kManagementAudit{
    .name = "management_audit",
    .up = R"sql(
CREATE TABLE management_audit (
  id INTEGER PRIMARY KEY,
  trace_id TEXT NOT NULL,
  actor_user_id INTEGER NOT NULL,
  operation TEXT NOT NULL,
  target_type TEXT NOT NULL CHECK (target_type IN ('user', 'chat', 'profile')),
  target_id INTEGER NOT NULL,
  confirmation_id TEXT NOT NULL,
  idempotency_key TEXT NOT NULL UNIQUE,
  status TEXT NOT NULL CHECK (status IN ('pending', 'applied', 'failed')),
  code TEXT NOT NULL,
  created_at TEXT NOT NULL
);
CREATE INDEX management_audit_created_at ON management_audit (created_at);

CREATE TABLE pending_confirmations (
  nonce TEXT PRIMARY KEY,
  trace_id TEXT NOT NULL,
  actor_user_id INTEGER NOT NULL,
  operation TEXT NOT NULL,
  target_type TEXT NOT NULL CHECK (target_type IN ('user', 'chat', 'profile')),
  target_id INTEGER NOT NULL,
  expires_at TEXT NOT NULL,
  created_at TEXT NOT NULL
);
CREATE INDEX pending_confirmations_expiry ON pending_confirmations (expires_at);
)sql",
    .down = R"sql(
DROP TABLE pending_confirmations;
DROP TABLE management_audit;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_015_MANAGEMENT_AUDIT_HPP
