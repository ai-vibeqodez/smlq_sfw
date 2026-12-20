# 188 — storage: share the bind chain, the transaction and the cosine search

**Status: decided, not implemented.**

## Why

A new statement in `lib/infra/storage/src` costs about 12 lines, 9 of them copy-paste, each write repeating its name
three times as a literal. `sqlite_memory_store.cpp` has been split six times "for the 500-line ceiling":
`sqlite_personality_store.cpp:4`, `sqlite_mood_store.cpp:3`, `sqlite_note_store.cpp:4`, `sqlite_web_store.cpp:5`,
`sqlite_attitude_store.cpp:4`, `sqlite_provider_usage.cpp:4`. The ceiling binds: the next table forces a seventh split.

Reliability consequence of the same copies: the five transaction sites hold `BEGIN IMMEDIATE` with no RAII guard, so an
exception between the begin and the `COMMIT`/`ROLLBACK` lines (a binder that throws, an allocation on the error path)
leaves the connection inside the transaction with the file's write lock held — no rollback runs, and every later
writer on that file fails its busy wait until the process restarts. A scope-owned `Transaction` makes that unreachable.

- 32 prepare-check lines of the form `if (stmt.rc() != SQLITE_OK) return std::unexpected(failure(...))` (9 in
  `sqlite_memory_store.cpp` alone: `:198,224,258,281,312,350,378,400,430`) and 124 `if (rc == SQLITE_OK) rc = bind_…`
  lines (31 in `sqlite_memory_store.cpp`, 31 in `sqlite_audit_store.cpp`, 14 in `sqlite_web_store.cpp`); each write
  repeats its name three times (`save_now`, `sqlite_memory_store.cpp:194-211`).
- The `BEGIN IMMEDIATE` / error-before-`ROLLBACK` / `COMMIT` scaffold is four copies
  (`sqlite_personality_store.cpp:89-120`, `sqlite_web_store.cpp:137-162`, `sqlite_deferred_turn_store.cpp:142-160`,
  `history_importer.cpp:166-180`) and `migrator.cpp:79-102` is a fifth variant.
- The cosine ranking loop is three copies (`sqlite_memory_store.cpp:319-334`, `sqlite_note_store.cpp:204-221`,
  `sqlite_web_store.cpp:218-236`), the embedding upsert three more (`sqlite_memory_store.cpp:247-268`,
  `sqlite_note_store.cpp:125-145`, `sqlite_web_store.cpp:174-194`) and the counted coroutine wrapper 26 times.

## Acceptance Criteria

1. `Statement::bind(...)` in `sqlite_statement.hpp` — a variadic chain that applies each binder and keeps the first
   non-`OK` code — and `Statement::check(std::string_view what, const core::TraceId&)`, so each write reads
   `Statement s{db_, kInsert}; if (auto failed = s.bind(a, b, c, d)) return failed;` with its name written once.
2. `class Transaction` — `BEGIN IMMEDIATE` in the constructor, `commit()`, `ROLLBACK` in the destructor unless committed
   — replaces the four lambda scaffolds and the fifth variant in `migrator.cpp:79-102`. The error is still built before
   the rollback, which is why the lambdas exist (`sqlite_personality_store.cpp:92`).
3. `rank_by_cosine(span<const Row>, query, limit, ToHit)` in `sqlite_vector.hpp` serves the three searches and
   `upsert_embedding(db, sql, owner, model, vector)` the three embedding writes; the ranking takes a `span` and moves
   hits out as today — it must not add a copy. Optional: a `counted()` template wrapping each `x_now` with its counter.
4. `grep -c 'if (rc == SQLITE_OK) rc = ' lib/infra/storage/src/*.cpp` is 0 or near it; `grep -c 'BEGIN IMMEDIATE'
   lib/infra/storage/src/*.cpp` totals 1 (today 5).
5. `sqlite_memory_store.cpp` is under 400 lines; `make lines-check` passes.
6. No behaviour change on the error-free path: same SQL, same bind order, same error classification;
   `storage_test.cpp:220` (the bounded, ranked, chat-scoped search) and its note and web counterparts pass unchanged, as
   do `deferred_store_test.cpp` and `history_import_test.cpp`. The one new behaviour is the rollback on an exception.
7. A storage test per store: a throw inside the `Transaction` scope rolls back — the row written before the throw is
   absent, and the next write on another connection succeeds at once.
8. The `ponytail:` markers at `sqlite_memory_store.cpp:304` and `sqlite_web_store.cpp:204` move with their lines;
   `docs/DEBT.md` is regenerated in the same commit so `make debt-check` passes.
9. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only — a
   scope-owned `Transaction` is destroyed on a coroutine frame, on a connection several coroutine threads share).
10. One commit: `refactor(storage): share the bind chain, the transaction and the cosine search`, deleting this task
    file.

## Files

1. `lib/infra/storage/src/sqlite_statement.hpp`, `sqlite_vector.hpp`: `Statement::bind`/`check`, `Transaction`,
   `rank_by_cosine`, `upsert_embedding`.
2. The stores under `lib/infra/storage/src/` that the Why names, plus `migrator.cpp` and `turn_trace_store.cpp`.
3. `lib/infra/storage/tests/`: `storage_test.cpp`, `notes_store_test.cpp`, `web_store_test.cpp`,
   `deferred_store_test.cpp`, `history_import_test.cpp`, `audit_store_test.cpp`, each with a new rollback case;
   `docs/DEBT.md`.

## Dependencies

- After 184, whose owning `Connection` and `storage_error` the helpers build on, and after 177, which lands first:
  its journal batch is one more `Transaction` user, and the "`BEGIN IMMEDIATE` once" criterion is read after it.
- 179 adds a migration row to `migrator.cpp` and cases to `storage_test.cpp` and `web_store_test.cpp`: any order.
- #8/#10 (task 154): not a storage-backend migration — the helpers are SQLite-only and leave with the store.
- `docs/DEBT.md`: the two rows of criterion 8 change line.

## Out of scope

- The busy-wait markers' upgrade path (`docs/DEBT.md`) and the connection plumbing (184's).
- A vector extension or any change to what a search ranks: the `docs/DEBT.md` rows for `sqlite_memory_store.cpp:304`
  and `sqlite_web_store.cpp:204` stay, on their new lines.
- The audit and deferred stores' own error codes: `storage_error` lets them adopt 184's classification; not this task.
- The performance theme's review of the search path: the template takes a `span` and adds no copy.
