# 182 — storage: use synchronous=NORMAL on the WAL store and journal connections

**Status: decided, not implemented.**

## Why

`open_database` configures WAL, foreign keys and the busy timeout and nothing else, so SQLite's compiled default
applies — `synchronous=FULL`, which in WAL mode syncs the WAL file at every commit. Each message, reply, embedding,
fact, mood and standing row is its own autocommit transaction on the store's connection, on the lane's thread: 7 to
10 syncs per exchange in the default configuration, more with the facts a turn stores. On NVMe-backed volumes that is
noise; on SD or eMMC, network and virtualised disks it is the dominant non-model cost of a turn. The documented
settings never chose FULL — it is the library's default.

This is a durability trade-off the owner accepts first: in WAL mode `NORMAL` keeps the file consistent and a
committed transaction survives an application crash; what it gives up is the last commits after an OS crash or a
power loss. Telegram does not re-deliver, so those rows are gone until a backup is restored. The expected effect is
one sync fewer per row written, and a store that no longer waits on the volume's flush.

- `lib/infra/storage/src/database.cpp:56-64` — `journal_mode=WAL`, `foreign_keys=ON`, `busy_timeout=5000`; no
  `PRAGMA synchronous` anywhere in the tree. `docs/MEMORY.md:22-23` lists the same three settings.
- `lib/infra/storage/src/sqlite_memory_store.cpp:194-211` (`save`), `:220-237` (`attach_media_text`), `:247-268`
  (`save_embedding`), `:394-411` (`upsert_fact`, once per accepted fact —
  `lib/domains/brain/src/turn/turn_pipeline_tails.cpp:215-232`).
- `lib/infra/storage/src/sqlite_mood_store.cpp:72-87` and `lib/infra/storage/src/sqlite_attitude_store.cpp:73-87` —
  the two state rows, one commit each.
- `docs/EVENT_FLOW.md:483-484` — "the claim is on disk before the operation's request": the audit store keeps FULL.

## Acceptance Criteria

1. `open_database` takes a durability parameter (or a second entry point names it). The conversation store, the
   deferred queue, the history importer and the turn journal (its writer and its readers) open with
   `PRAGMA synchronous=NORMAL`; the management audit store keeps the default FULL.
2. A storage test calls `open_database` on a scratch file with each value and reads `PRAGMA synchronous` on the
   returned handle — 1 for the `NORMAL` callers, 2 for the audit store's.
3. Every behaviour test is unchanged; no crash-durability test is added — the trade-off is documented instead.
4. Measure: `strace -c -e trace=fsync,fdatasync` over a short run with a few exchanges — the sync count per exchange
   drops to the checkpoint-time syncs only; and the wall time of one `save` + `save_embedding` pair on the target
   volume, before and after.
5. `docs/MEMORY.md` § The database names the setting and what a power loss can cost (the last seconds of
   conversation rows, a mood or standing update, a queue row); `docs/DEPLOYMENT.md` § Backups and restore moves if it
   states what a restore can lose. `docs/e2e/runtime-cli.md` E2E-CLI-04 keeps its Assert lines — a requested
   shutdown still leaves the last turn journalled and stored.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
7. One commit: `perf(storage): use synchronous=NORMAL on the WAL store and journal connections`, deleting this task
   file.

## Files

1. `lib/infra/storage/src/database.hpp`, `database.cpp` (`open_database`) and its callers:
   `sqlite_memory_store_factory.cpp:20`, `sqlite_deferred_turn_store.cpp:198`, `turn_trace_store.cpp:60` and `:246`,
   `history_importer.cpp:292`, `sqlite_audit_store.cpp:335` (the one that keeps FULL).
2. Tests: `lib/infra/storage/tests/storage_test.cpp` — the `PRAGMA synchronous` case.
3. Docs: `docs/MEMORY.md`, `docs/DEPLOYMENT.md`.

## Dependencies

- Independent of 184 (storage: one error reporter, exec wrapper, owning `Connection`) — the pragma sits beside the
  connection it will own; land in either order, whichever lands second rebases in `database.cpp`.
- After 177 and 178 an exchange makes fewer commits; this task removes the sync from each that remains — no order is
  required. With #8/#10 (the cutover, task 154) the setting becomes the new backend's own.
- `docs/DEBT.md`: the `sqlite_*.cpp:6` busy-wait markers are orthogonal and stay.

## Out of scope

- `NORMAL` on the audit store, or any setting weaker than NORMAL; a per-store or per-deployment toggle
  (`storage.*`): the value is fixed per connection, not configurable.
- Batching the store's writes (177, 178) and paying the busy-wait markers (a storage thread).
- A crash test: what a power loss can cost is documented, not reproduced.
