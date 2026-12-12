/** @file 011_notes.hpp Tools' step: the chat's reference snippets and the vectors that find them by meaning */

#ifndef STORAGE_MIGRATIONS_011_NOTES_HPP
#define STORAGE_MIGRATIONS_011_NOTES_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* A note is its own table, not a message: retention never touches it, and its text is the user's reference data
   (a code, a flag) rather than conversation. `created_at` is the store's own UTC clock in the fixed-width text form
   every date here uses, so the newest-first reads and the keyword index need no caller's clock. The vector is keyed
   by the note row itself, so deleting the note deletes its embedding in the same statement. */
inline constexpr Migration kNotes{
    .name = "notes",
    .up = R"sql(
CREATE TABLE notes (
  id INTEGER PRIMARY KEY,
  chat_id INTEGER NOT NULL,
  text TEXT NOT NULL,
  created_at TEXT NOT NULL
);
CREATE INDEX notes_chat_time_idx ON notes (chat_id, created_at DESC);
CREATE TABLE note_embeddings (
  note_id INTEGER PRIMARY KEY REFERENCES notes(id) ON DELETE CASCADE,
  model TEXT NOT NULL,
  dimension INTEGER NOT NULL CHECK(dimension > 0),
  vector BLOB NOT NULL,
  created_at TEXT NOT NULL
);
)sql",
    .down = R"sql(
DROP INDEX notes_chat_time_idx;
DROP TABLE note_embeddings;
DROP TABLE notes;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_011_NOTES_HPP
