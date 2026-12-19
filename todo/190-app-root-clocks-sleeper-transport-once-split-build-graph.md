# 190 — app: name the root's clocks, sleeper and transport; split build_graph

**Status: decided, not implemented.**

## Why

The root is where "which clock, which sleeper" is decided once (`docs/COMPOSITION.md` § Rules 3); instead it is decided
27 times per build and once more in `brain::create_orchestrator` (`orchestrator.cpp:121`). Two sleeper signatures for
one concept is why the comfy lambda differs from the other five. And the MCP conversion is 14 lines of untested app
glue with a fallback the contract forbids.

- `app/src/wiring/graph.cpp` (464 lines): `[] { return std::chrono::steady_clock::now(); }` 16 times and the
  `system_clock` form 5 times; the sleeper lambda 6 times (`:261-264,308-310,392-394,401-403,413-415,420-422`) in two
  signatures — `comfy::sleep_fn` returns `Task<void>` (`lib/infra/comfy/include/comfy/comfy_client.hpp:75`) while
  `wiring::sleep_fn` and `brain::sleep_fn` return the awaiter (`wiring/schedule.hpp:25`, `brain/echo_delay.hpp:48`).
- The transport block — `make_curl_transport(…)`, then `tel::Critical("app: libcurl could not be initialised …")` and
  `kExitConfig` — is six copies (`graph.cpp:158-162,203-207,226-230,248-252,294-298,341-345`).
- `build_graph` is one function body of 380 lines (`graph.cpp:50-429`) building telemetry, the bus, five stores, the
  channel, seven clients, tools, the orchestrator and five root jobs; the last eight commits touching it are all `feat`.
- The MCP mapping `McpServerSettings` → `McpServerConfig` (`graph.cpp:321-335`) sits between two core structs that
  describe one server (`config/mcp.hpp:19-39`, `mcp/mcp.hpp:51-61`; the defaults duplicated as `2`/`10` seconds and
  `{2000}`/`{10000}` ms). Its `setting.transport == "stdio" ? stdio : http` (`:324`) silently falls back to http, while
  `core/mcp/mcp.hpp:26-28` promises "never a silent fallback"; only `lib/core/src/config/mcp.cpp:135-137` keeps it so.

## Acceptance Criteria

1. `app/src/wiring/clock.hpp` names the root's production collaborators once — `steady_clock`, `wall_clock` and
   `async_sleep` (awaiter-returning) — and `graph.cpp` passes the names. `comfy::sleep_fn` takes the awaiter-returning
   form; the `job_gate.hpp:26` `ponytail:` marker is untouched.
2. `make_transport(const char* what)` in `graph.cpp` returns `expected<shared_ptr<http::IHttpTransport>, int>`,
   with the one `Critical` line and `kExitConfig`; the six copies become six calls.
3. `build_graph` is split along the comments that already divide it: `wiring/stores.cpp` (the five `create_*` calls,
   `:79-122`), `wiring/clients.cpp` (seven clients, `:148-350`) and `wiring/brain_and_jobs.cpp` (tools, orchestrator,
   intake, writer, four jobs, `:360-422`); `graph.cpp` keeps telemetry, the bus, the channel and the call order; each
   new file opens with its `/** @file */` block and is listed in `app/CMakeLists.txt`.
4. `core::mcp_server_config(const McpServerSettings&) -> std::expected<McpServerConfig, std::string>` in
   `core/mcp/mcp.hpp`, refusing an unknown transport, so the fallback is gone. A new `lib/core/tests/config_test.cpp`
   case asserts it maps both transports, the two timeouts and the defaults, and refuses an unknown transport.
5. `grep -c 'steady_clock::now()' app/src/wiring/graph*.cpp` is 1; the sleeper lambda appears once in `app/src`;
   `graph.cpp` is under 250 lines and every new file under 500 (`make lines-check`).
6. No behaviour change: same objects, same construction order (the split functions run in today's sequence), same log
   lines. `app/tests/app_test.cpp`, `runtime_shutdown_test.cpp`, `test_backup.cpp`, `test_retention.cpp`,
   `test_web_ingest.cpp` and `test_storage_metrics.cpp` pass unchanged — they pin the shutdown order and each job's
   timing through `ManualStop` and the fake clocks; the fallback's removal is unobservable (the parser refuses it).
7. `docs/COMPOSITION.md` § Current seams keeps its substance: the root still picks the concrete clocks.
8. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only — the files that
   spawn the cancelled tasks move; the root's shutdown seams are in this diff); `make test PRESET=gcc-15-debug`, and on
   Windows `make test PRESET=msvc-debug` (three sources join `app/CMakeLists.txt`; a `core` header changes too).
9. One commit: `refactor(app): name the root's clocks, sleeper and transport; split build_graph`, deleting this task
   file — or two, the gate green after each, if the conversion outgrows the mapping: first the root's names and the
   split, then `mcp_server_config` with its case, which deletes this task file.

## Files

1. New `app/src/wiring/clock.hpp`, `wiring/stores.cpp`, `wiring/clients.cpp`, `wiring/brain_and_jobs.cpp` (declared in
   `wiring/graph.hpp` or a private sibling); `app/src/wiring/graph.cpp`, `schedule.hpp`; `app/CMakeLists.txt`.
2. `lib/infra/comfy/`: `include/comfy/comfy_client.hpp` and `src/comfy_client.cpp` (the sleeper's signature);
   `src/job_gate.hpp` (marker untouched).
3. `lib/core/include/core/mcp/mcp.hpp`, `lib/core/src/config/mcp.cpp` (the conversion, beside `validate_mcp`),
   `lib/core/tests/config_test.cpp`; `docs/COMPOSITION.md`.

## Dependencies

- 155 edits the `create_orchestrator` call in `graph.cpp` (`:367-375`), which the split moves into
  `wiring/brain_and_jobs.cpp`: land 155 first, or rebase it onto the split.
- 161 shares `app/CMakeLists.txt` (its `config_diff.cpp`) and moves the reload diff into `app/src/config_diff.cpp`; no
  other shared file and no landing order. 175 does not touch `graph.cpp`.
- No `ponytail:` marker moves (`job_gate.hpp:26` stays); no relation to #8/#10.

## Out of scope

- Which concrete clock, sleeper or transport the root picks: the choices stay, only their spelling.
- The domain factories' own collaborators (`create_channel`, `create_orchestrator`, `create_tool_executor`).
- `app/src/runtime.cpp`'s shutdown sequence and its six spawn blocks: the order is the point.
- `app/config.*.json.example`, `docker/` and `.github/`: not touched. Making `McpServerSettings` and `McpServerConfig`
  one type: the conversion is named and tested, the two structs stay.
