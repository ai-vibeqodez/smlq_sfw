# 184 — storage: one error reporter, one exec wrapper, one owning connection

**Status: decided, not implemented.**

## Why

Every new statement path in `lib/infra/storage` re-derives its failure line, its `sqlite3_exec` and its connection's
close by hand, so "who logs, who counts, who closes" is answered again per class — and the copies already disagree:
`history_importer.cpp:124-126` passes `rc` to a format string with one `{}` (fmt drops it); `:151-153` logs a bind
failure as "cursor write failed". Paths below are under `lib/infra/storage/src/`.

- The same `storage: … trace_id=… code=… (…)` `Error` line is hand-built 11 times: six followed by the
  `sqlite_errors_total` counter (`sqlite_audit_store.cpp:319,327`, `sqlite_deferred_turn_store.cpp:173,182,190`,
  `sqlite_memory_store.cpp:460`) and five log-only refusals (`history_export_parser.cpp:35`, `history_importer.cpp:52`,
  `sqlite_memory_store.cpp:146`, `sqlite_note_store.cpp:73,84`).
- `sqlite3_exec` is wrapped four ways (`database.cpp:29-31`, `migrator.cpp:56-63`, `history_importer.cpp:59-68`,
  `sqlite_deferred_turn_store.cpp:164-177`) and also called raw (`sqlite_personality_store.cpp:89,95,116,118`,
  `sqlite_web_store.cpp:137,143,158,160`, `sqlite_backup.cpp:98`).
- One connection is owned three ways: a raw `sqlite3*` closed by hand (`sqlite_memory_store.cpp:157-159`,
  `sqlite_audit_store.cpp:91-93`, `sqlite_deferred_turn_store.cpp:55-57`, `turn_trace_store.cpp:178-181`),
  `struct Connection` (`turn_trace_store.cpp:49-57`) and a `unique_ptr` alias (`sqlite_backup.cpp:23`); nine
  `sqlite3_close` calls under `src/`, 38 under `tests/`.

## Acceptance Criteria

1. One failure path: `storage_error(code, message, trace_id, std::optional<SqliteErrorKind>, telemetry)` in
   `database.hpp`/`database.cpp` writes the one line, counts when a kind is given and returns the `Error`; the 11 sites
   call it, the five log-only refusals passing `std::nullopt`. `SqliteMemoryStore::failure`'s result-code classification
   (`sqlite_memory_store.cpp:466-486`) moves beside it; the audit, deferred and importer stores keep their own codes.
2. `open_database` returns a move-only `Connection` (deleter `sqlite3_close`) instead of the raw pointer
   (`database.hpp:21`); the four raw-pointer owners hold it; `turn_trace_store.cpp`'s `struct Connection` and
   `sqlite_backup.cpp`'s alias are deleted.
3. `exec(sqlite3*, std::string_view sql, std::string_view what, const core::TraceId&)` sits beside `open_database`; the
   deferred store's member, the importer's free function and `migrator.cpp` use it. `kBusyTimeout{5000}` (a
   `std::chrono::milliseconds` constant) replaces the two literals (`database.cpp:64`, `sqlite_backup.cpp:56`).
4. `grep -c 'tel::Error("storage: {} trace_id={} code={} ({})"' lib/infra/storage/src/*.cpp` totals 1 (today 11); no
   `sqlite3_close` under `lib/infra/storage/src` outside `Connection`'s deleter and none under
   `lib/infra/storage/tests`: `tests/testing.hpp`'s `open_raw` (`:189-193`) becomes an RAII `Db` for the 38
   `sqlite3_close(raw)` calls of its eleven test files.
5. No behaviour change: same statements, same pragmas, same log text, same counters. Every storage test binary passes
   with its assertions unchanged — the error lines are byte-identical and `storage_test.cpp:363` still pins a schema
   error's code. The two importer messages keep theirs except the stray `rc`, formatted as its siblings do
   (`(sqlite {})`); none is asserted.
6. No file is added or moved, so no `CMakeLists.txt` changes and `docs/MODULES.md` is untouched; `database.hpp`'s
   `/** @file */` block names its widened role; no `ponytail:` marker changes line (`docs/DEBT.md` stays as generated).
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only — a
   `Connection` outlives a thread boundary, `turn_trace_store.cpp:164-183`); `make fuzz` (Linux only — the
   `storage export` target drives `parse_export()` in `history_export_parser.cpp`, whose `invalid()` moves).
8. One commit: `refactor(storage): one error reporter, one exec wrapper, one owning connection`, deleting this task
   file.

## Files

1. `lib/infra/storage/src/database.hpp`, `database.cpp`: `storage_error`, `Connection`, `exec`, `kBusyTimeout`.
2. Every other file under `lib/infra/storage/src/` that the Why names: the owners, the raw `sqlite3_exec` callers and
   the log-only sites.
3. `lib/infra/storage/tests/testing.hpp` and its eleven test files.

## Dependencies

- After 177 (journal batch commit) and 182 (synchronous=NORMAL), which land first in this connection code (182 allows
  either order — whoever lands second rebases in `database.cpp`); before 188, whose helpers build on `Connection`.
- 177 and 179 open a second raw connection through `testing::open_raw`: whichever lands second converts it to `Db`.
  179's migration row in `migrator.cpp` is otherwise independent.
- #8/#10 (the SQLite → PostgreSQL cutover, task 154) remove these stores: worth doing only while they exist. No
  `ponytail:` marker moves: the three `ponytail: a busy wait blocks a pool thread` markers stay on line 6.

## Out of scope

- The busy wait itself: the three markers' "a storage thread" upgrade path (`docs/DEBT.md`).
- The bind chain, the transaction scaffold and the cosine search: task 188.
- The hand-written inverse parsers (`sqlite_memory_store.cpp:125-133`, `sqlite_audit_store.cpp:61-83`,
  `turn_trace_store.cpp:93-110`): the enum round-trip was seen and not filed.
- The trace writer's queue (177's) and any storage backend other than SQLite (#8/#10, task 154).
