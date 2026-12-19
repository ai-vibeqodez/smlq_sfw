# 181 — channel_tg: gate the to_string of unhandled TDLib updates on log level

**Status: decided, not implemented.**

## Why

Every TDLib update the channel does not handle falls to the switch's `default:` branch, which serialises the whole
object tree with `td_api::to_string` only to log its first word — and `Log` takes its arguments as function
parameters, so the string is built before the level check discards the line. On the default `INFO` level that is pure
waste on the single receive thread, synchronously between two `receive()` calls: it delays the next update and so the
handling of a real message, at start-up when TDLib replays every chat the account is in and in busy groups (a user
account also receives `updateUserStatus`, `updateChatLastMessage` with a whole message, read receipts and typing for
every chat it is in). One `to_string` per update bounds it, hence low; the expected effect is that nothing is
serialised unless the line is written. Two lines fix it.

- `lib/domains/channel_tg/src/channel/tg_channel_auth.cpp:407-428` — the `default:` branch; `:425`
  `td_api::to_string(*update)`, `:426` the Debug line that reads only the type name; `:292-405` — the eight update
  types the switch does handle.
- `lib/infra/telemetry/include/telemetry/logger.hpp:47-60` — the arguments are evaluated by the caller before
  `ShouldLog` runs.
- `lib/domains/channel_tg/src/channel/tg_channel_loop.cpp:89-116` and `:156-166` — the single receive thread, which
  handles each update inline.
- `app/config.base.json` — `logging.level: "INFO"`.

## Acceptance Criteria

1. The two lines are wrapped in `if (tel::Logger::ShouldLog(core::LogLevel::Debug))` — the gate `Log` itself
   applies; the Debug line and its type-name-only output are exactly as they are, and a one-line comment says why the
   gate is there.
2. `lib/domains/channel_tg/tests` with the fake TDLib client and `LogCapture`: an unhandled update
   (`updateUserStatus`) — at the Info level no line is captured and the loop handles the update that follows; at
   Debug the line `channel_tg: unhandled update updateUserStatus` is captured once (pins the type-name extraction).
3. No metric and no `docs/e2e/` case changes: the line is still emitted at Debug, so the cases of
   `docs/e2e/inbound-filter.md` see what they see today.
4. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
5. One commit: `perf(channel_tg): gate the to_string of unhandled TDLib updates on log level`, deleting this task
   file.

## Files

1. `lib/domains/channel_tg/src/channel/tg_channel_auth.cpp` — the `default:` branch of `handle_update_impl`.
2. Tests: `lib/domains/channel_tg/tests/` — the two-level case, beside `test_receive_boundary.cpp`.

## Dependencies

- Independent of 189 (channel_tg: `as_result`/`shape_error` once), which touches `channel_queries.cpp`, and of 160
  (channel_tg: count a TDLib-refused `sendMessage`). Not a #8/#10 matter; no `docs/DEBT.md` marker is paid.

## Out of scope

- Logging the unhandled update's body, or a table of TDLib type names instead of `to_string`.
- Subscribing to fewer updates through TDLib options, and the receive loop's 100 ms `receive()` timeout
  (`tg_channel_loop.cpp:158`), which costs ten condvar wake-ups a second at most.
