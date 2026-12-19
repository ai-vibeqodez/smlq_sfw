# 157 — infra/mcp: size the client's worker by the server count, not one

**Status: decided, not implemented.**

## Why

Every MCP request — the refresh's `initialize` and `tools/list`, a turn's `tools/call`, for every configured server —
runs on the client's one `HttpWorker{1}`, so a request is FIFO behind whatever is in flight. A server that hangs (a
stdio child that starts and never answers, or one that stalls inside `tools/call`) holds that thread for its whole
timeout: 5 s per `initialize` or `tools/list`, `call_timeout_sec` for a call — up to 600 s — while the caller gave up
at 10 s. Another, healthy server's tool call issued in that window is queued behind it and reaches its server only
when the thread is free; when the healthy call itself needs more than what is left of its budget, or a second hung
server is due in the same pass (5 s each, one after another), the executor's 10 s deadline fires first and the model
reads `tool_timeout` for a server that is up. The fail-open promise — a server that is down removes only its own —
holds for the catalog and fails for latency. `McpClient::stop()` drains the queue before it returns, so each queued
hung request also adds its timeout to the shutdown. The decisive evidence:

- `lib/infra/mcp/src/mcp_client.cpp:107` — `http::HttpWorker worker{1};`; `list_tools` (`:320-324`) and `call_tool`
  (`:326-332`) both run on it; `lib/infra/http/include/http/http_worker.hpp:9-10` names `size` as the client's
  concurrency cap; `docs/MODULES.md:71` says "its own worker thread".
- `lib/infra/mcp/include/mcp/mcp_client.hpp:50` — `list_timeout{5000}`; `lib/core/include/core/config/mcp.hpp:38` —
  `call_timeout_sec = 10`, allowed up to 600 (`docs/CONFIGURATION.md:75`).
- `lib/domains/tools/src/providers/mcp_provider.cpp:212-229` — the refresh runs `pass()` at once and then every
  second; `:277-296` — each due server blocks it in `client_->list_tools(...).result()`, one after another.
- `mcp_client.cpp:148-168` — a server that failed is re-initialised on its next list; `:157` is where a hung child
  costs the full `list_timeout`.
- `lib/domains/brain/src/tools/tool_runner.hpp:42` and `lib/domains/tools/src/executor/tool_executor.cpp:197-207` —
  the 10 s deadline and its `tool_timeout` answer.
- `docs/e2e/mcp.md:13-25` (E2E-MCP-01) covers a server that refuses the connection, a fast failure; a server that
  accepts and never answers is untested.

## Acceptance Criteria

1. `McpClient::Impl` owns one `http::HttpWorker{1}` per `ServerTransport`, built beside it in the constructor loop
   (`mcp_client.cpp:80-88`): `list_tools_now` and `call_tool_now` run on their server's worker, so a request waits
   only behind its own server's and different servers proceed together. A shared pool of N is not the shape: one
   worker per server keeps a refresh's list and a call to the same server from overlapping, which
   `StdioTransport::request` relies on (`stdio_transport.cpp:259-263` refuses a second concurrent request).
2. `next_id` (`mcp_client.cpp:102`, used at `:157`, `:184`, `:252`) is taken under `mutex` or made atomic — it is
   safe today only because one thread issues every request.
3. `McpClient::stop()` joins every worker; a worker's join stays bounded by the requests it accepted.
4. A case in `lib/infra/mcp/tests/mcp_stdio_test.cpp` (the `child_factory` rig): server A's child never answers;
   while `list_tools(A)` is in flight, `call_tool(B)` for a listed B tool returns before A's `list_timeout`, asserted
   on the ManualClock or the fake's recorded lines.
5. The same case asserts the two children saw distinct request ids (the `next_id` guard).
6. `docs/e2e/mcp.md` gains "a hung server does not delay another server's call"; `docs/MODULES.md:71` and
   `docs/EVENT_FLOW.md` § 3 (*MCP servers join the same catalog*) say "one request thread per server".
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only) — the diff
   adds threads, a mutex-guarded counter and joins at shutdown.
8. One commit: `fix(infra/mcp): size the client's worker by the server count, not one`, deleting this task file.

## Files

1. `lib/infra/mcp/src/mcp_client.cpp` (the per-server workers, `next_id`, `stop()`).
2. Tests: `lib/infra/mcp/tests/mcp_stdio_test.cpp` and `stdio_fake.hpp` (a second scripted child).
3. `docs/e2e/mcp.md`, `docs/MODULES.md`, `docs/EVENT_FLOW.md`.

## Dependencies

- After 159: the stdio transport's `abandoned` set is written without the mutex and is safe only while one thread
  issues requests; 159 removes it first.
- Adjacent to 176 (http: curl connection reuse): both change how the MCP threads reach `IHttpTransport` —
  independent, rebase whichever lands second.
- Independent of 154 (the PostgreSQL cutover); pays no DEBT marker; nothing under ai-warevo/.github.

## Out of scope

- Shortening `list_timeout` or `call_timeout_sec`, or skipping the refresh of a failed server: the window stays
  `kMcpRefreshWindow{60}`.
- The `tool_timeout` answer for a call to the hung server itself: a hung provider outlives its call (the
  `tool_executor.cpp:198` marker); 156 handles the provider that completes late.
- One process per server, or a network executor.
- The HTTP transport's own connection handling (176) and the MCP codec (169).
