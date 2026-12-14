# Backup scenarios

What the nightly backup of the conversation database is: one copy at local 02:00 that SQLite itself makes and then
verifies, the rotation that keeps seven daily and four weekly files, and what a night that cannot write costs. Every
case is a `drive=graph` run: the app's `BackupJob` over a real temp database, with the injected clock, calendar and
sleeper the retention cases use.

**Sources:** [MEMORY § Backups](../MEMORY.md#backups), [DEPLOYMENT § Backups and restore](../DEPLOYMENT.md#backups-and-restore),
[E2E_SCENARIOS § The assertion surfaces](../E2E_SCENARIOS.md#the-assertion-surfaces).

The clock stands at `2025-12-09T02:00:00Z` and the calendar is fixed to UTC, so a backup is named
`state-2025-12-09.sqlite3` and every date in a case is the one a reader can check by hand. The backup directory is
`backups/` beside `storage.path`.

### E2E-BACKUP-01 — A night's backup is one copy, and it is verified before it counts
- **Tag:** [auto-e2e] · drive=graph · source: [MEMORY § Backups](../MEMORY.md#backups)
- **Setup:** the runner builds the app's `BackupJob` over a fresh temp DB holding one message, with the production
  copy (`VACUUM INTO` then `PRAGMA integrity_check`); the wall clock reads `2025-12-09T02:00:00Z`, the calendar is
  fixed to UTC, and the recording sleeper returns immediately on its first wait and throws `OperationCanceledException`
  on its second; the backup directory does not exist yet
- **Action:** start the job, let the first wake-up complete, cancel it
- **Assert:**
  - log: one `Info` line `backup: wrote state-2025-12-09.sqlite3 verified`
  - log: one `Info` line `backup: rotation removed=0` — the first night has nothing to rotate
  - log: no `Error` line containing `backup: copy failed`

### E2E-BACKUP-02 — The rotation keeps seven daily and four weekly backups
- **Tag:** [auto-e2e] · drive=graph · source: [MEMORY § Backups](../MEMORY.md#backups)
- **Setup:** the `BackupJob` of E2E-BACKUP-01 over a fresh temp DB holding one message; `backups/` already holds
  twenty dated files named `state-YYYY-MM-DD.sqlite3` for 2025-11-19…2025-12-08, plus `notes.txt` and
  `state-2025-13-40.sqlite3`, which are not this job's files; the same clock, calendar and sleeper as E2E-BACKUP-01
- **Action:** start the job, let the first wake-up complete, cancel it
- **Assert:**
  - log: one `Info` line `backup: rotation removed=12` — 21 files cut to the newest seven days and the Sundays
    `2025-12-07`, `2025-11-30` and `2025-11-23`

### E2E-BACKUP-03 — A copy that fails is one Error and the rotation is left exactly as it was
- **Tag:** [auto-e2e] · drive=graph · source: [MEMORY § Backups](../MEMORY.md#backups)
- **Setup:** the `BackupJob` of E2E-BACKUP-01 over a fresh temp DB; `backups/` holds the twenty dated files of
  E2E-BACKUP-02; the copy seam is scripted to answer `memory_schema_error` with `file is not a database`, which is what
  the storage module reports for a copy that failed its integrity check; the same clock, calendar and sleeper
- **Action:** start the job, let the first wake-up complete, cancel it
- **Assert:**
  - log: one `Error` line containing `backup: copy failed [memory_schema_error]` and `does not pass its integrity check`
  - log: no line containing `backup: rotation` — nothing was kept or deleted for a night that produced nothing

## Notes

- The rotation reads the names of the file it wrote, `<stem>-YYYY-MM-DD.sqlite3`, and touches nothing else in the
  directory; a `.part` file is what a crash left of an unfinished copy, so it is removed rather than counted.
- A night that is skipped — no room on the volume, the local calendar unavailable, the directory unusable, today's file
  already written — is a `Warn` or a `Debug` line and no rotation. The cases for those live beside the job in
  `app/tests`, not here: their seams are the injected free-space answer and the restarted run.
- The restore is not a case: it is the operator command in [DEPLOYMENT](../DEPLOYMENT.md#backups-and-restore) — copy a
  backup into the database's place and start the bot — and `app/tests` runs it as a drill over a real backup file.
