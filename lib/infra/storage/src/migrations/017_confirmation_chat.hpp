/** @file 017_confirmation_chat.hpp A pending confirmation's asking chat and the key of the call it resumes */

#ifndef STORAGE_MIGRATIONS_017_CONFIRMATION_CHAT_HPP
#define STORAGE_MIGRATIONS_017_CONFIRMATION_CHAT_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* A confirmation is the owner's second step in the chat that asked, so the row carries that chat and the key of the
   proposing call. Both are bounded ids/tokens, never a nonce, a text or an argument: the row still has no column a
   phone number, a username, a bio, a title, a path or message text could reach. Defaults keep a row written before
   the columns existed readable; the gate refuses a resumed row whose key is empty. */
inline constexpr Migration kConfirmationChat{
    .name = "confirmation_chat",
    .up = R"sql(
ALTER TABLE pending_confirmations ADD COLUMN chat_id INTEGER NOT NULL DEFAULT 0;
ALTER TABLE pending_confirmations ADD COLUMN idempotency_key TEXT NOT NULL DEFAULT '';
)sql",
    .down = R"sql(
ALTER TABLE pending_confirmations DROP COLUMN idempotency_key;
ALTER TABLE pending_confirmations DROP COLUMN chat_id;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_017_CONFIRMATION_CHAT_HPP
