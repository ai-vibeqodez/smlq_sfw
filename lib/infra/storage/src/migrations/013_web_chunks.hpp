/** @file 013_web_chunks.hpp Web's second step: the overlapping chunks of every stored document, and the vectors a turn
    finds them by */

#ifndef STORAGE_MIGRATIONS_013_WEB_CHUNKS_HPP
#define STORAGE_MIGRATIONS_013_WEB_CHUNKS_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* A document is stored whole (012) and read in pieces: its excerpt is split into overlapping chunks, each embedded
   once so a turn can rank the pieces that match it. A chunk belongs to its document — the foreign key cascades, so
   a deleted document takes its chunks and their vectors — and `(document_id, chunk_index)` is both the order a reader
   rebuilds the text in and the index that finds a document's chunks without a scan. The vector table is the notes'
   shape: keyed by the chunk row itself, the dimension checked above zero, `created_at` the store's own UTC clock. */
inline constexpr Migration kWebChunks{
    .name = "web_chunks",
    .up = R"sql(
CREATE TABLE web_chunks (
  id INTEGER PRIMARY KEY,
  document_id INTEGER NOT NULL REFERENCES web_documents(id) ON DELETE CASCADE,
  chunk_index INTEGER NOT NULL,
  text TEXT NOT NULL,
  created_at TEXT NOT NULL
);
CREATE INDEX web_chunks_document_idx ON web_chunks (document_id, chunk_index);
CREATE TABLE web_chunk_embeddings (
  chunk_id INTEGER PRIMARY KEY REFERENCES web_chunks(id) ON DELETE CASCADE,
  model TEXT NOT NULL,
  dimension INTEGER NOT NULL CHECK(dimension > 0),
  vector BLOB NOT NULL,
  created_at TEXT NOT NULL
);
)sql",
    .down = R"sql(
DROP TABLE web_chunk_embeddings;
DROP INDEX web_chunks_document_idx;
DROP TABLE web_chunks;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_013_WEB_CHUNKS_HPP
