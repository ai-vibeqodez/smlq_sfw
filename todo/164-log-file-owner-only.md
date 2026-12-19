# 164 — telemetry: create the log file owner-only instead of 0644

**Status: decided, not implemented.**

## Why

The log is the one file the process writes that is not made owner-only. spdlog creates it 0644, again on every
rotation, while the session directory, the outbox, the database directory, the image output, the speech cache and
the backups all go through `platform::ensure_private_directory`. The logging policy keeps every secret out of the
log, but the file carries chat and user ids, `husband_user_id`, the session path and the proxy's `server:port`: on a
shared host — a `make local` run beside other accounts, a development container's bind mount — any local user can
read the operator's conversation metadata. It is defence in depth: the policy protects the file today, and one future
log line is one review away from depending on its mode.

- `lib/infra/telemetry/src/logger.cpp:62-79` — `OpenFile` hands the path to `rotating_file_sink_mt` and never looks at
  the file's mode or its directory.
- spdlog 1.17.0, the package `conan/conan.lock` pins: `include/spdlog/details/os-inl.h:140` opens the file with
  `mode_t(0644)` and `:476` creates a missing parent with `mkdir(path, 0755)`;
  `include/spdlog/sinks/rotating_file_sink.h:24-29` — the sink takes `file_event_handlers`, whose `after_open`
  (`common.h:336`) runs on every open (`details/file_helper-inl.h:51-52`), a rotation included.
- `lib/shared/platform/src/posix/private_dir.cpp:12-33`, `lib/shared/platform/include/platform/private_dir.hpp:20-27`
  — the owner-only directory both halves make; its callers: `tg_channel_loop.cpp:47`, `outbound_voice.cpp:33`,
  `database.cpp:38`, `comfy_files.cpp:54`, `speech_cache.cpp:146`, `app/src/wiring/backup.cpp:200`.
- `app/src/wiring/logging.cpp:34-37` and `tg_channel_auth.cpp:49` — what the log names; `app/config.base.json:100` —
  `smlq_sfw.log` in the working directory of a host run; `app/config.prod.json.example:4`.
- `lib/infra/telemetry/CMakeLists.txt:40-43` — the `if(BUILD_TESTING AND NOT WIN32)` block a POSIX-only test joins;
  `tests/metrics_http_test.cpp` is the precedent.

## Acceptance Criteria

1. `Logger::OpenFile` creates a missing parent owner-only through `platform::ensure_private_directory` and never
   re-modes one that exists — a host run's `logging.file` sits in the working directory, which is not the log's to
   tighten.
2. A platform trio, `lib/shared/platform/include/platform/file_mode.hpp` with `src/posix/file_mode.cpp` and
   `src/win32/file_mode.cpp`, listed in `PLATFORM_SOURCES` of `lib/shared/platform/CMakeLists.txt`:
   `restrict_to_owner(path)` — POSIX creates a missing file with mode 0600 or chmods an existing one — and
   `file_is_owner_only(path)`. The win32 halves change nothing and answer "not supported": the owner-only parent's
   DACL (`private_dir.hpp:22-23`) is the protection there. That half carries a `ponytail:` naming the ceiling and its
   upgrade path, a per-file protected DACL, and `docs/DEBT.md` is regenerated in the same commit.
3. The file is made owner-only before the sink is built — an existing file that had to be tightened gets one `Warn`
   — and again on every open, rotations included: the sink is built with `file_event_handlers` whose `after_open`
   calls `restrict_to_owner`, neither throwing nor logging, and an unsupported answer leaves the sink open.
4. A POSIX-only test, `lib/infra/telemetry/tests/logger_file_test.cpp`, under the `if(BUILD_TESTING AND NOT WIN32)`
   block of `lib/infra/telemetry/CMakeLists.txt` (never `#ifndef _WIN32` in a test): after `OpenFile`,
   `file_is_owner_only` answers true for the log file; a missing parent is created owner-only and an existing 0755 one
   is left as it is; a pre-existing 0644 file is tightened with one `Warn`; a write past a 1 MiB `max_size_mb` leaves
   the new file owner-only.
5. `lib/shared/platform/tests/posix_test.cpp` asserts the two helpers themselves — a 0600 file, a 0644 file, a
   directory — through surfaces that already exist.
6. The `logging.file` row of `docs/CONFIGURATION.md` and `docs/RUNTIME.md § Logging` state the mode, and that a log
   another account reads (a `logrotate` run as a different user) no longer can.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED` (`debt-check` covers the new marker);
   `make test PRESET=gcc-15-debug` plus `make test PRESET=msvc-debug` on Windows (a platform trio and two
   `CMakeLists.txt` files change).
8. One commit: `hardening(telemetry): create the log file owner-only instead of 0644`, deleting this task file.

## Files

1. `lib/infra/telemetry/src/logger.cpp`.
2. The trio `lib/shared/platform/include/platform/file_mode.hpp`, `src/posix/file_mode.cpp`,
   `src/win32/file_mode.cpp`; `lib/shared/platform/CMakeLists.txt`.
3. Tests: the new `lib/infra/telemetry/tests/logger_file_test.cpp` and `lib/infra/telemetry/CMakeLists.txt`;
   `lib/shared/platform/tests/posix_test.cpp`.
4. `docs/CONFIGURATION.md`, `docs/RUNTIME.md`, `docs/DEBT.md` (regenerated by `scripts/gen_debt.py`).

## Dependencies

- None. A `ponytail:` is added and none is paid: `docs/DEBT.md` moves in the same commit, which 166 (ci: rules-check
  + debt-check on every PR) makes a required check — no landing order.
- 185 (telemetry: metric table) edits the metric sources, not `logger.cpp`: independent.
- Unrelated to #8/#10; nothing under ai-warevo/.github.

## Out of scope

- The console sink: stdout and stderr stay the operator's channel, the QR fallback included
  (`lib/domains/channel_tg/src/channel/tg_channel_factory.cpp:29-43`).
- A per-file protected DACL on Windows: the win32 half is a stub; the owner-only parent is the protection there.
- The log's content: the "never a secret at any level" policy is unchanged — this task sets the mode only.
- Descriptors an MCP stdio child inherits (the TTS socket, `lib/shared/platform/src/posix/tcp_stream.cpp:102`): not
  addressed.
- `logging.file` empty (console only), the rotation size and the retained count: unchanged.
