/** @file 012_web_documents.hpp Web's step: the metadata and the excerpt of every document the poll kept, under a hash of
    its canonical address */

#ifndef STORAGE_MIGRATIONS_012_WEB_DOCUMENTS_HPP
#define STORAGE_MIGRATIONS_012_WEB_DOCUMENTS_HPP

#include "migrations/migration.hpp"

namespace aw::smlq_sfw::infra::storage::migrations {

/* A row is what a page or a feed item *is* — its title, where it was fetched from, the plain text the extractor kept
   and when — never the page: the body is bounded and stripped before it is a document, and what does not fit the
   contract never reaches this table. `url_hash` is the SHA-256 of the canonical address, the identity a repeat is
   recognised by; the index serves the one statement that both looks a repeat up and inserts, and `fetched_at` is the
   fetch's own instant on the poll's clock, in the fixed-width text form every date here uses, so the newest-first
   read is a sort and the window is a text comparison. */
inline constexpr Migration kWebDocuments{
    .name = "web_documents",
    .up = R"sql(
CREATE TABLE web_documents (
  id INTEGER PRIMARY KEY,
  url_hash TEXT NOT NULL,
  source_url TEXT NOT NULL,
  title TEXT NOT NULL,
  excerpt TEXT NOT NULL,
  fetched_at TEXT NOT NULL
);
CREATE INDEX web_documents_hash_time_idx ON web_documents (url_hash, fetched_at DESC);
)sql",
    .down = R"sql(
DROP INDEX web_documents_hash_time_idx;
DROP TABLE web_documents;
)sql",
};

} // namespace aw::smlq_sfw::infra::storage::migrations

#endif // STORAGE_MIGRATIONS_012_WEB_DOCUMENTS_HPP
