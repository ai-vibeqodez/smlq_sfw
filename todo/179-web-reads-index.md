# 179 — storage: index web chunks and documents by time so reads stop at LIMIT

**Status: decided, not implemented.**

## Why

The two web reads order by a time column that no index leads with, so SQLite scans and sorts the whole table on every
call and only then cuts to its `LIMIT`. The chunk search feeds every embedded chunk — its 4 KiB vector BLOB included
— through a temp B-tree on each turn with recall; the fallback document read scans every stored excerpt (up to 12,000
code points each) to answer three. Nothing prunes these tables — five new documents per 15-minute poll, up to 16
chunks each — so the cost grows without bound, and after weeks of feeds it is the dominant store cost of a reply. The
marker at `sqlite_web_store.cpp:204` describes a "2,000-chunk cosine scan"; the plan is a sort of the whole table
first. Only with `web.enabled`, which is off by default. The expected effect is an index-ordered scan that stops at
the `LIMIT`, with the same 2,000 answers as today.

- `lib/infra/storage/src/sqlite_web_store.cpp:49-52` (`kSelectWebChunksSearch`) and `:37-38`
  (`kSelectRecentWebDocuments`) — the two `ORDER BY … LIMIT ?` reads; `:204` — the marker.
- `lib/infra/storage/src/migrations/012_web_documents.hpp:28` and `013_web_chunks.hpp:26` — the only two indexes;
  neither leads with the ordering column.
- `EXPLAIN QUERY PLAN` on the migration schema (in-memory SQLite 3.55.0; the build pins 3.49.1 —
  `conan/conanfile.py:31`): today `SCAN e` + `USE TEMP B-TREE FOR ORDER BY` and `SCAN web_documents` + `USE TEMP
  B-TREE FOR ORDER BY`; with `(created_at DESC, id DESC)` and `(fetched_at DESC, id DESC)` the plans become `SCAN c
  USING INDEX web_chunks_time_idx` and `SCAN web_documents USING INDEX web_documents_fetched_idx`, no sorter.
  Single-column DESC indexes in the style of `conversation_messages_chat_time` change neither plan.
- `lib/domains/brain/src/turn/turn_pipeline.cpp:357-378` — both reads sit on the reply path of every turn with recall.
- `app/src/wiring/web_ingest.hpp:32,41` — the poll's growth; no production `DELETE FROM` names a web table
  (`docs/MEMORY.md:358`).

## Acceptance Criteria

1. A migration `lib/infra/storage/src/migrations/018_web_time_idx.hpp` creates `web_chunks_time_idx ON
   web_chunks(created_at DESC, id DESC)` and `web_documents_fetched_idx ON web_documents(fetched_at DESC, id DESC)`;
   its `down` drops both; it is appended to `kSteps` (`lib/infra/storage/src/migrator.cpp:37-53`). The two statements
   are unchanged.
2. `lib/infra/storage/tests/web_store_test.cpp`: a case opens the store's file raw (`testing::open_raw`) and steps
   `EXPLAIN QUERY PLAN` for both statements with literal binds — no plan row mentions `TEMP B-TREE` and each names
   its index; the window case (`:285-317`, the newest 2,000 only) stays green under the new plan, on the pinned
   SQLite 3.49.1 as well as the one the plan was read on.
3. `storage_test.cpp`'s migration pins move to 18 and the `rollback_to` round trip drops both indexes.
4. Measure: `web_search_latency_seconds` on a store seeded with several times `kWebSearchCandidates` chunks, before
   and after.
5. `docs/MEMORY.md` § Schema lists both indexes. `docs/e2e/web-retrieval.md` E2E-WEB-17 and E2E-WEB-18 keep their
   Assert lines — the window is still the newest 2,000 embedded chunks of the query's model and dimension, and an
   empty search still falls back to the newest documents.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
7. One commit: `perf(storage): index web chunks and documents by time so reads stop at LIMIT`, deleting this task
   file.

## Files

1. `lib/infra/storage/src/migrations/018_web_time_idx.hpp` (new) and `lib/infra/storage/src/migrator.cpp`.
2. Tests: `lib/infra/storage/tests/web_store_test.cpp`, `lib/infra/storage/tests/storage_test.cpp`.
3. Docs: `docs/MEMORY.md`.

## Dependencies

- With #8/#10 (the cutover, task 154): the two indexes are schema and move with the backend — land before 154, or
  re-express them there in the new backend's DDL.
- Independent of 184 and 188 (the store's error reporter and bind chain), which touch neither the statements nor the
  schema.
- `docs/DEBT.md`: `sqlite_web_store.cpp:204` (the cosine over the 2,000) stays; if its text is edited in passing,
  regenerate the page in the same commit.

## Out of scope

- A retention setting for web documents and chunks — a `web.*` key is a feature and belongs in a phase plan, per the
  rule that a setting arrives with the feature that reads it.
- The application-side cosine over the 2,000 candidates (the marker's upgrade path: a vector extension, #8/#10).
- Rebuilding `conversation_messages_chat_time` as `(chat_id, created_at DESC, id DESC)`: that plan already stops at
  its `LIMIT` through a last-term block sort.
