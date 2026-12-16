# 154 — storage: the conversation lives in PostgreSQL 16 with pgvector

**Status: decided, not implemented.**

## Why

SQLite has carried the whole durable state as one file behind three seams: `core::IMemoryStore`,
`core::IAuditStore` and `core::IDeferredTurnStore`. That is why the database choice never reached a domain, and why
the choice can now be changed in one module. The VPS already runs PostgreSQL 16 with pgvector, so the seam is worth
cashing in: concurrent connections instead of one writer behind a mutex, native `timestamptz` instead of a
stringly-typed ordering key, and vector distance in the database instead of a C++ cosine over a bounded window (the
storage rows of [DEBT](../docs/DEBT.md)). There is no data to migrate — the new database starts empty — so this
is the cheapest moment for a breaking driver change. This file is the decision and the ordered cutover the roadmap
asked for when the scaling trigger arrived ([Roadmap § Beyond the plans](../docs/ROADMAP.md#beyond-the-plans)).

## Affected surface

- **`core::storage` — the seams, unchanged.** `IMemoryStore` (the conversation, embeddings, facts, personality, mood,
  attitude, notes, web documents and chunks, and provider usage, with its `kSearch*`/`kMax*` contract numbers),
  `IAuditStore` (claim, finish, pending, and the confirmation open/consume/sweep) and `IDeferredTurnStore` (save, due,
  remove) keep every signature. Only their file comments stop naming SQLite: `memory_store.hpp`'s "the PostgreSQL
  migration remains a later change" note becomes the present.
- **`lib/infra/storage` — replaced, not patched.** `database.{hpp,cpp}` (open and pragmas become a pool and a
  connection), `migrator.{hpp,cpp}` and the 17 `migrations/*.hpp` (DDL and `user_version` become SQL and
  `schema_migrations`), `sqlite_statement.hpp` and `sqlite_vector.hpp` (the statement wrapper and the application-side
  cosine), the `sqlite_*` store translations, `sqlite_backup.cpp` (deleted), `turn_trace_store.cpp`,
  `history_importer.{hpp,cpp}` (the cursor's `rowid`), `storage_time.{hpp,cpp}` (boundary formatting only), the
  factory functions and every test helper.
- **`app` — wiring and commands.** `core::StorageConfig` and its validation, `wiring/graph.cpp`'s store openers,
  `BackupJob`/`rotate_backups`/`latest_backup_time` (deleted), `StorageMetricsJob`, `RetentionJob` (same schedule, a
  new prune call), `--import-history`, `--approve-personality`, `--traces`/`--trace`, `eval_turn.cpp`'s per-case
  store, the telemetry label enum and metric, the Compose volumes and local service, and the `app/tests` /
  `app/tests/e2e` harnesses.

## Decisions

- **Client: `libpqxx` 7.x, with `libpq` as its transitive.** ConanCenter's `libpqxx` recipe (BSD-3-Clause) and
  `libpq` (PostgreSQL licence) are pinned exactly in `conan/conanfile.py` and `conan/conan.lock`, added to
  `lib/infra/storage/CMakeLists.txt` under `PRIVATE_DEPS`, and recorded in
  [DEPENDENCIES](../docs/DEPENDENCIES.md) with the `libpq` obligation. libpqxx is preferred over raw `libpq` because
  the existing code already has a hand-written statement/result layer: RAII transactions, typed parameters and null
  handling reduce that layer instead of doubling it, and its exceptions are caught in one adapter so none crosses a
  seam. The generated CMake target name is verified against the pinned recipe; the lock and the licence row move
  together ([Development § Conan and lockfiles](../docs/DEVELOPMENT.md#conan-and-lockfiles)). If the recipe cannot
  build under one preset, raw `libpq` behind the same adapter is the fallback and the rest of the plan is unchanged.
- **Vectors: pgvector, unconstrained `vector` column, ranked with `<=>`.** The `embeddings`, `note_embeddings` and
  `web_chunk_embeddings` tables store `pgvector`'s `vector` type and keep `model` and `dimension` columns. Every
  search filters `model` and `dimension` and orders by the cosine distance operator, so a row of another space is
  never compared. The type is deliberately left without a dimension at cutover: an indexed pgvector column must pin
  one, and task 150 still allows a 768 → 1024 model change. The existing `kSearchCandidates` / `kNoteSearchCandidates`
  / `kWebSearchCandidates` windows stay in the first port; dropping them, pinning the dimension and adding an HNSW
  index is a measured follow-up, not this task.
- **Time: `timestamptz`.** Instants are native timestamps bound from `core::Timestamp`; `storage_time` remains only as
  the boundary formatter for the CLI, the log and a `TurnTraceRow`. `provider_usage.day` stays a `YYYY-MM-DD` TEXT, as
  the client's clock spells it. The store-owned `created_at`/`updated_at` become `now()`, which is the server's
  transaction clock, exactly as `strftime(…,'now')` was SQLite's.
- **Migrations: the same 17 phase steps, translated, with `schema_migrations`.** There is no data, but the steps are
  also the audit trail of which phase created which table, so each `up`/`down` pair is translated one-for-one in the
  existing order. The runner records `(version, name, applied_at)` in `schema_migrations`, holds one
  `pg_advisory_lock` for the run, runs each step in its own transaction and still refuses a version newer than the
  build. `002_embeddings` asserts that the `vector` extension is already installed rather than creating it: the DBA
  owns that privilege.
- **Backups are the database's, not the bot's.** `VACUUM INTO`, `PRAGMA integrity_check`, the file rotation, the
  nightly `BackupJob`, the `backup_last_success_timestamp_seconds` gauge and the `backups.md` scenarios all describe a
  file the app owns. PostgreSQL is a server with its own `pg_dump` / WAL archiving / snapshot story, so the bot stops
  copying bytes: [DEPLOYMENT](../docs/DEPLOYMENT.md#backups-and-restore) becomes the operator's `pg_dump -Fc`
  schedule, off-host retention and `pg_restore` drill, and the backup-age panel is removed. `storage_size_bytes`
  survives, read as `pg_database_size(current_database())`.
- **Config: discrete connection fields, never a DSN string.** `storage.host`, `storage.port`, `storage.database`,
  `storage.user`, `storage.password`, `storage.sslmode`, `storage.max_connections` and `storage.connect_timeout_ms`
  replace `storage.path`. The password is one field, so it is wiped by `wipe_config_secrets` and is never part of a log
  line, a metric label or a validation message
  ([Configuration § Security rules](../docs/CONFIGURATION.md#security-rules)).
- **The error taxonomy keeps its codes and gains an honest metric.** `memory_db_busy` (402) becomes "serialization
  failure, deadlock, lock timeout or statement timeout", `memory_schema_error` (403) covers SQLSTATE class `42`/`3F`
  and a missing `vector` extension, and `storage_query_fail` (401) is every other statement. `sqlite_errors_total`
  is renamed `storage_errors_total{kind="busy|schema|query"}` with the same three label values, and a unique-key
  refusal stays `storage_query_fail`, as `save_personality_profile`'s test pins.

## Acceptance Criteria

1. **The connection section exists and fails closed.** `StorageConfig` holds the eight connection fields plus the two
   retention values; `storage.path` is refused by name (the parser's unknown-key rule); host, database and user are
   non-empty, port is 1–65535, `sslmode` is `disable|require|verify-ca|verify-full`, the pool size and connect timeout
   are positive; `storage.password` is cleared by `wipe_config_secrets` and appears in no message. `app/config.base.json`
   and every `app/config.*.json.example` carry the new keys, and the legacy-path refusal is one test in
   `lib/core/tests/config_test.cpp`.
2. **The dependency builds on both presets.** `libpqxx` (and `libpq`) are exact requirements in `conan/conanfile.py`,
   the standalone `sqlite3` requirement, its options and its `docs/DEPENDENCIES.md` row are removed (TDLib's own
   bundled SQLite stays), the lock is refreshed with `make local-lock PRESET=gcc-15-debug`,
   `lib/infra/storage/CMakeLists.txt` links the recipe's target, and `docs/DEPENDENCIES.md` names the new versions,
   the licences and the obligations. A clean `make deps && make build` on the clang and GCC presets succeeds, and no
   header from the library is included outside the storage module.
3. **One pool, bounded deadlines, mapped errors.** A `PgPool` in `lib/infra/storage` opens `storage.max_connections`
   connections before the graph is built, applies `connect_timeout` and the per-session `statement_timeout`,
   `lock_timeout` and `search_path`, pings a borrowed connection and replaces a broken one once. `create_memory_store`
   answers only after a successful connection and migration; a failure is `storage_unavailable` and exit `3`.
   SQLSTATE `40001`, `40P01`, `55P03` and `57014` map to `memory_db_busy`, `42*`/`3F*` to `memory_schema_error`, and
   everything else to `storage_query_fail`; every path is one `Error` line and one `storage_errors_total` increment.
4. **The schema is migrated by the runner, not by hand.** All 17 translations exist as `up` and an exact `down`:
   identity keys replace `INTEGER PRIMARY KEY`, `DOUBLE PRECISION` replaces `REAL`, `timestamptz` replaces the text
   date, `CHECK` constraints and `ON DELETE CASCADE` stay, and `import_cursor` gets an identity `id` with `source`
   as `UNIQUE` instead of the primary key, because the current "newest cursor for this content" lookup orders by
   `rowid` and PostgreSQL has none. `schema_migrations` answers "which step ran"; a fresh database migrates, a second
   open writes nothing, a version past the build is `memory_schema_error`, `rollback_to` runs every `down` back to 0
   and up again, two simultaneous starts serialise on the advisory lock, and a missing `vector` extension is the
   schema error with the operator's remedy in the message.
5. **Every store method keeps its contract.** `sqlite_*` becomes `postgres_*`; the three interfaces are unchanged
   (only their comments stop naming SQLite). Idempotent saves, the media-text upsert race, the newest windows, the
   `(chat_id, key)` confidence rule, the append-only profile transaction, one row per mood/attitude, the note ceiling
   and text bound, the web dedup insert, the deferred batch delete and the audit claim/confirmation pair behave as
   `docs/MEMORY.md` § Schema says. `notes_matching` keeps its ASCII case-insensitive `LIKE` semantics through
   `ILIKE` under the database's `C` collation, or the change is stated in the same commit. No `sqlite3` or `SQLITE_`
   remains under `lib/infra/storage`, `app/` or the storage tests.
6. **Semantic search is the database's.** The three vector tables store pgvector values; the three searches filter
   `model` and `dimension`, keep their candidate windows and rank with `<=>` (score `1 - distance`); a row of another
   model/dimension, a vector whose stored dimension disagrees with its `dimension` column, and a non-finite or
   zero-norm vector are excluded from a ranking exactly as today, and a write refuses the vectors the old
   `encode_vector` refused (a `CHECK (vector_dims(embedding) = dimension)` is the wrong-length BLOB's replacement).
   No application-side cosine remains. The `ponytail:` cosine markers in `sqlite_memory_store.cpp`,
   `sqlite_note_store.cpp` and `sqlite_web_store.cpp` are deleted and `docs/DEBT.md` regenerated, and
   `storage_test.cpp`, `notes_store_test.cpp` and `web_store_test.cpp` pin ranking, chat scope, the windows and every
   skip against the real database.
7. **The wiring and every command use the pool.** `app/src/wiring/graph.cpp` builds one pool and hands it to the
   memory, audit and deferred stores, to the asynchronous trace writer and to the retention prune; `RetentionJob`
   keeps its local-03:00 schedule and cutoff semantics. `--import-history`, `--approve-personality`, `--traces` and
   `--trace` borrow a connection instead of a path, `app/src/eval_turn.cpp` creates and drops a per-run schema instead
   of `state.sqlite3`, and readiness flips only after the migration. A connection lost after start is a runtime
   `storage_query_fail` (one `Warn`/`Error`, never a failed reply), not a crash.
8. **The file-shaped operations are gone.** `verify_database`, `backup_database`, `rotate_backups`, `BackupJob`,
   `latest_backup_time`, the `backups/` directory and the `-wal`/`-shm` reasoning are deleted with their tests;
   `StorageMetricsJob` reports the database size through the pool; the Compose `db_data` volume and its mounts go, and
   the local overlay gains a `pgvector/pgvector:pg16` service so a host or container run has a database.
   `DEPLOYMENT.md` carries the `pg_dump -Fc` schedule, the off-host copy and the `pg_restore` drill.
9. **The tests run against PostgreSQL, not against a mock.** `lib/infra/storage/tests` and the app/e2e files that open
   a scratch file get one `ScratchDatabase` that reads `SMLQ_TEST_DATABASE_URL`, creates a uniquely named schema,
   points `search_path` at it and drops it at the end; the raw `sqlite3` helpers become parameterised `libpqxx`
   statements. A missing test database fails the case with a message, never skips it. The backup cases and the
   `docs/e2e/backups.md` page are removed or rewritten beside the operator drill, and the e2e cases that name SQLite
   specifics move in the same commit: `memory.md` E2E-MEMORY-04/05 (busy/locked and a raw malformed row),
   `observability.md` E2E-OBS-10/11 (trace rows and commands) and `configuration.md`/`runtime-cli.md` (the keys, the
   startup line and the commands). `E2E_SCENARIOS.md`'s index follows any retired page.
10. **The documentation is the new truth in the same commit.** [MEMORY](../docs/MEMORY.md) § The database, Schema,
    Retention, Backups, History import, Failures, Observability and Tests; [CONFIGURATION](../docs/CONFIGURATION.md)
    § Keys, Validation and Security rules; [DEPLOYMENT](../docs/DEPLOYMENT.md) § Backups and restore, Database
    migration and Health check; [DOCKER](../docs/DOCKER.md) § Development and production Compose and the observability
    dashboard; [LOCAL](../docs/LOCAL.md) § The development container; [RUNTIME](../docs/RUNTIME.md) § Command line,
    Exit codes, Turn traces and Health endpoint; `README.md`'s store line; `docs/COMPOSITION.md`'s `IAuditStore` row.
    The `gcc-15-tsan.supp` entry for SQLite and the matching paragraph in
    [Development § Warnings and sanitizers](../docs/DEVELOPMENT.md#warnings-and-sanitizers) go with it.
11. **The gates pass, with the database available.** `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`;
    `make test PRESET=gcc-15-debug`; `make asan && make tsan` because the pool and the asynchronous writer changed
    (the documented TSan-container failure still stops and reports, it is not a pass); `make fuzz` only if a fuzzed
    header moved; `make docs-check` and `make debt-check`. Because the storage tests now need a server, the gate's
    database is the blocker in § Blockers, not something the task can narrow.
12. **One commit:** `feat(db)!: sqlite->postgres`, deleting this task file and carrying the code, the tests, the docs
    and the e2e cases together.

## Blockers

1. **The server, its credentials and its extension.** The owner must supply host, port, database, role, password,
   `sslmode` and whether a pooler sits in front (a transaction-mode pooler breaks session-level `search_path` and
   advisory locks unless they are scoped per transaction). pgvector must be installed and `CREATE EXTENSION vector`
   must already exist, or the role must own the database and be allowed to create it; the migration refuses with an
   operator remedy, not a silent fallback.
2. **A database for the gate and for CI.** `make local-gate` and the app/e2e tests need PostgreSQL 16 + pgvector, and
   the repository's workflows have no such service today. Adding one is a `.github/workflows` change the implementer
   cannot make without the owner's approval (the task rules reserve it); until it is granted, the gate cannot be
   green and the task must stop rather than weaken or skip the storage tests.
3. **Backup ownership must be agreed before the `BackupJob` is deleted.** If the VPS's PostgreSQL has no `pg_dump` /
   WAL-archiving / snapshot schedule, removing the bot's nightly copy removes the only backup. The operator drill in
   `DEPLOYMENT.md` must exist first, or the app keeps a documented `pg_dump` wrapper as a second option.
4. **Blocking DB calls inside coroutines.** The SQLite store calls were microseconds behind a mutex; a PostgreSQL call
   is a socket round trip on the coroutine's own thread. The pool bounds it with `statement_timeout`, but if the
   reply path measures the stall, the follow-up is libpq's async API or a dedicated storage thread, not a second
   mutex.
5. **The eval harness and task 150.** `app/src/eval_turn.cpp` builds a fresh file per case; it needs a per-run schema
   and a drop, and the eval runner must not leave schemas behind. `todo/150` still says "no pgvector"; this task does
   not train or choose a model, and the unconstrained `vector` column keeps 150's dimension change possible, but
   whichever lands first amends that line so the two documents do not disagree.

## Files

1. `lib/core/include/core/config/storage.hpp`, `lib/core/src/config/storage.cpp`, `lib/core/tests/config_test.cpp`,
   `app/config.base.json`, the `app/config.*.json.example` templates, `app/src/config_reload.cpp`,
   `app/include/app/config_loader.hpp`, `app/src/config_loader.cpp`.
2. `conan/conanfile.py`, `conan/conan.lock`, `docs/DEPENDENCIES.md`, `lib/infra/storage/CMakeLists.txt`.
3. `lib/infra/storage/include/storage/`, `lib/infra/storage/src/` (the pool, `postgres_*`, `migrator`, the translated
   `src/migrations/`, `storage_time`, `history_importer`, `turn_trace_store`), `lib/core/include/core/telemetry/`
   and `lib/infra/telemetry/` for the metric rename.
4. `app/src/wiring/graph.cpp`, `backup.{hpp,cpp}`, `storage_metrics.{hpp,cpp}`, `retention.{hpp,cpp}`,
   `app/src/personality.cpp`, `app/src/traces.cpp`, `app/src/eval_turn.cpp`, `app/include/app/runtime.hpp`.
5. `lib/infra/storage/tests/`, `app/tests/`, `app/tests/e2e/`, `docs/e2e/`, `docs/E2E_SCENARIOS.md`.
6. `docs/MEMORY.md`, `docs/CONFIGURATION.md`, `docs/DEPLOYMENT.md`, `docs/DOCKER.md`, `docs/LOCAL.md`,
   `docs/RUNTIME.md`, `docs/COMPOSITION.md`, `docs/DEVELOPMENT.md`, `docs/DEBT.md`, `README.md`,
   `docker/compose.yml`, `docker/compose.local.yml`, `docker/compose.prod.yml`, `cmake/gcc-15-tsan.supp`.

## Dependencies

- The owner's PostgreSQL 16 + pgvector server, the connection values, the extension privilege and the test database of
  § Blockers, plus approval for the CI service.
- `todo/153` and `todo/150` stay as they are, except that 150's "no pgvector" line is amended if this lands first; the
  unconstrained `vector` column keeps 150's 768 → 1024 dimension change possible either way.
- No domain change is expected: the three interfaces stay the seam. A domain that needs a SQL type would mean the
  cutover reached past `infra`, which is the signal the change is wrong.

## Out of scope

- Migrating the existing SQLite data. The new database starts empty; the old file is left untouched for the operator.
- An HNSW/IVFFlat index, a pinned vector dimension, and dropping the candidate windows. Those are a follow-up after
  the search is measured on real data.
- A second vector space, multi-model search, or per-provider vector tables.
- PgBouncer, replication, failover, backup tooling or a database container in production: the VPS owns the server.
- Moving TDLib's own session database off SQLite; that file is TDLib's, not Memory's.
- An ORM, a query builder or a second storage abstraction over the pool.
