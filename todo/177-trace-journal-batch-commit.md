# 177 — storage: write turn-journal steps in one transaction per drained batch

**Status: decided, not implemented.**

## Why

The turn journal's worker wakes per step, prepares the `INSERT` and steps it as its own autocommit transaction. A
traced turn records 4–7 steps — one per generation, one per tool call, a `confirm_interrupt` — so it syncs the WAL
4–7 times where once would do. The journal shares the conversation's file: while the worker holds the write lock, a
store write on the lane's thread waits in SQLite's busy handler, the documented "a busy wait blocks a pool thread"
ceiling. The cost per sync is the volume's flush latency; it binds on every deployment with a journal and is largest
on SD, network and virtualised disks. The docs promise only that `record()` enqueues and the turn never waits on
SQLite — batching keeps both.

- `lib/infra/storage/src/turn_trace_store.cpp:186-201` — `run()` pops and writes one step per wake; `:205-230` —
  `write()` builds one `Statement` and steps the autocommit `INSERT` of `:114-117`; `:143-162` — `record()` notifies
  per step.
- `lib/domains/brain/src/handlers/tracing_llm_client.cpp:58-67`, `lib/domains/brain/src/tools/tool_runner.cpp:129-139`
  and `lib/domains/brain/src/turn/turn_pipeline.cpp:476-481` — the steps a turn records.
- `lib/infra/storage/src/database.cpp:56-64` — the journal's connection is opened with WAL and no
  `PRAGMA synchronous`, so the default syncs the WAL at every commit.
- `docs/MEMORY.md:22-23` (`busy_timeout=5000`) and `lib/infra/storage/src/sqlite_memory_store.cpp:6` — the busy-wait
  ceiling the lane pays.
- `lib/infra/storage/src/sqlite_deferred_turn_store.cpp:133-160` — the module's precedent: a tick's deletes in one
  `BEGIN IMMEDIATE … COMMIT`.
- `docs/RUNTIME.md:112-116` — the journal's promise: `record()` only enqueues, the turn never waits.

## Acceptance Criteria

1. `run()` moves the whole deque into a local batch under `queue_mutex_`, then one `BEGIN IMMEDIATE`, `kInsert`
   prepared once and stepped per step (`sqlite3_reset` + `sqlite3_clear_bindings` between), `COMMIT`.
2. On a failed step: `ROLLBACK`, the Warn as today, and that batch written back one step per transaction, so one bad
   row costs only itself; the worker keeps running for the next batch.
3. One `Debug` line per batch, `trace: batch written steps=<n>`. `record()` and `stop()` are unchanged, and the loop
   still returns only when `stopping_` is set and the queue is empty, so `stop()` drains the tail in at most one batch.
4. `lib/infra/storage/tests/turn_trace_test.cpp`: (a) N `record()` calls then `stop()` answer N rows with contiguous
   `step_index` (extend the first case); (b) the one-transaction pin: hold `BEGIN IMMEDIATE` on the file from a
   second raw connection (`testing::open_raw`), `record()` 20 steps, release the lock, `stop()` — the captured log
   holds exactly one `trace: batch written steps=20` line and `read_turn_trace_steps` answers all 20; (c) the
   existing failure case (`:134-149`, table dropped) still logs one Warn.
5. Measure, with Debug logs: `trace: batch written` lines per turn, before (one write per step) and after (one or two).
6. `docs/RUNTIME.md` § Turn traces gains the sentence that the writer commits a drained batch in one transaction.
   `docs/e2e/runtime-cli.md` E2E-CLI-04 and `docs/e2e/observability.md` E2E-OBS-10 keep their Assert lines — the
   last turn is still journalled once the lane is joined, and no column or record carries content.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. `make asan && make tsan` (Linux only): the worker's queue handling and the transaction.
9. One commit: `perf(storage): write turn-journal steps in one transaction per drained batch`, deleting this task
   file.

## Files

1. `lib/infra/storage/src/turn_trace_store.cpp` — `run()`, `write()`, `kInsert`.
2. Tests: `lib/infra/storage/tests/turn_trace_test.cpp`.
3. Docs: `docs/RUNTIME.md`.

## Dependencies

- Land first: 184 (storage: one error reporter, exec wrapper, owning connection) and 188 (storage: shared bind chain,
  Transaction, cosine) later restructure this transaction code and build on it.
- Independent of 178 and of 182 (the connection's pragmas). With #8/#10 (the cutover, task 154) the journal moves
  with the backend and the batching is re-expressed there.
- `docs/DEBT.md`: `sqlite_memory_store.cpp:6` (the busy wait) is mitigated, not paid — the marker stays.

## Out of scope

- Paying the busy-wait marker (a storage thread) and the journal's own retention (`turn_trace_store.cpp:129`).
- Dropping the queue's bound (`kMaxPendingSteps`) or making `record()` wait for its write.
- `PRAGMA synchronous=NORMAL` (182), which removes the sync from each commit that remains after this task.
