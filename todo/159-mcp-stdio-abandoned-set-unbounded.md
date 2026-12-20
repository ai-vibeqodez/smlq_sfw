# 159 — infra/mcp: drop the stdio transport's ever-growing abandoned-id set

**Status: decided, not implemented.**

## Why

`StdioTransport` records the id of every request that timed out in an `abandoned` set, so that a late answer to it
is dropped while a newer request waits. The set only grows: an entry is inserted on every timeout, and the one erase
is reached only when the late answer arrives while a different request is pending — `deliver_line` returns earlier
when the transport is idle, which is when a late answer normally lands, a minute or never after the timeout. A
configured stdio server that hangs after starting (it accepts the pipe and never answers) is initialised again by
every refresh, costs one id per attempt and never answers: about 1,440 nodes a day per such server, for the life of a
process meant to run for months, plus one per timed-out tool call. No metric and no log line observes the set, so
the growth is invisible until it is large. The decisive evidence:

- `lib/infra/mcp/src/stdio/stdio_transport.cpp:98` — `std::unordered_set<std::int64_t> abandoned;`; `:286-289` —
  every timed-out request does `abandoned.insert(id)`.
- `stdio_transport.cpp:128-140` — the only erase: `deliver_line` returns at `:130` when no request is pending, before
  the lookup at `:133-136`; after a timeout the next request is a minute away
  (`lib/domains/tools/src/providers/mcp_provider.hpp:41`, `kMcpRefreshWindow{60}`) or never comes.
- `stdio_transport.cpp:195-237` (`ensure_child`) replaces a dead child without touching the set; `:326-347` (`stop`)
  wipes the secrets and not the set.
- `lib/infra/mcp/src/mcp_client.cpp:102` — ids come from one monotonic counter (used at `:157`, `:184`, `:252`), so
  "below the pending id" needs no state.
- `lib/infra/mcp/tests/mcp_stdio_test.cpp:114-160` stalls two requests whose answers never come and asserts nothing
  about the state they leave; `docs/DEBT.md` lists no marker under `lib/infra/mcp`.

## Acceptance Criteria

1. The `abandoned` set is gone from `StdioTransport`: in `deliver_line`, after the `*id != pending.id` check, a
   response whose numeric id is below the pending request's id is ignored, and the insert at
   `stdio_transport.cpp:287` goes. The predicate is a small production function, so a test can pin it without a hook
   on the class.
2. A case in `lib/infra/mcp/tests/mcp_stdio_test.cpp`: after N stalled requests to a scripted child, late answers
   delivered while the transport is idle and then while a newer request is pending are all ignored, the newer
   request still receives its own answer, and a following request succeeds on the same child.
3. A unit test on the extracted predicate pins "older id is stale, same id is the answer, newer id is a protocol
   error" against literals in the test.
4. No `ponytail` marker is added or removed and `docs/DEBT.md` is unchanged.
5. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only) — the diff
   touches state shared by the client's worker thread and the reader thread.
6. One commit: `fix(infra/mcp): drop the stdio transport's ever-growing abandoned-id set`, deleting this task file.

## Files

1. `lib/infra/mcp/src/stdio/stdio_transport.cpp`, and `stdio_transport.hpp` if the predicate is declared there.
2. Tests: `lib/infra/mcp/tests/mcp_stdio_test.cpp` and `stdio_fake.hpp` (a child that answers late).

## Dependencies

- Before 157: the set is written by the client's worker without `mutex` (`stdio_transport.cpp:287`, after
  `lock.unlock()` at `:282`) and read by the reader thread under it (`:133`) — correct only while one thread issues
  every request. Removing it retires that latent race before 157 adds threads.
- Independent of 154 (the PostgreSQL cutover); pays no DEBT marker; nothing under ai-warevo/.github.

## Out of scope

- A bounded ring of ids as the replacement: the monotonic counter makes any state unnecessary. If a set is kept
  instead, it must be guarded by `mutex` and cleared in `ensure_child` and `stop`.
- The restart window, the deadlines and the reader thread of the transport.
- The MCP codec (169 fuzzes it later; the predicate is pure and adds no parser).
