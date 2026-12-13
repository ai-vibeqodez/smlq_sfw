/** @file 014_contact_attitude.hpp A contact's standing: closeness and trust, one row per chat */

#ifndef STORAGE_MIGRATIONS_014_CONTACT_ATTITUDE_HPP
#define STORAGE_MIGRATIONS_014_CONTACT_ATTITUDE_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* One row per chat, the chat id being the key: one contact's conduct never moves another's standing, and the husband's
   chat has no row at all — no proposal is ever made for it. The two numbers are plain reals and carry no CHECK,
   because their bounds are Brain's code, not the schema's: the engine clamps on every write and refuses an
   out-of-bounds row on read (`attitude_state_invalid`), so a value this build did not write is named rather than
   silently stored as fact. `updated_at` is the engine's own clock in the store's fixed-width text form, because the
   relax step is measured from it. */
inline constexpr Migration kContactAttitude{
    .name = "contact_attitude",
    .up = R"sql(
CREATE TABLE contact_attitude (
  chat_id INTEGER PRIMARY KEY,
  closeness REAL NOT NULL,
  trust REAL NOT NULL,
  updated_at TEXT NOT NULL
);
)sql",
    .down = R"sql(
DROP TABLE contact_attitude;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_014_CONTACT_ATTITUDE_HPP
