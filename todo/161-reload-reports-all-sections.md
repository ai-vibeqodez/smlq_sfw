# 161 — app: report mcp, web, voice and presence edits as restart-only on reload

**Status: decided, not implemented.**

## Why

An operator who disables a compromised MCP server, drops a feed whose address carries a credential, or turns voice
off, saves the file and reads `config_reload_total{result="unchanged"}` and no log line — while the running client
keeps listing the server each refresh window, the poll keeps fetching the feed and the synthesizer tool stays in the
catalog. The reload is the only live control over `mcp.enabled`, `web.enabled` / `web.feeds` and `voice.enabled`, and
it is silent for exactly those keys. `changed_keys` exists for this reason — its own comment says a key the log omits
is a key the operator believes applied — but its leaf list was written before the MCP, Web, Voice and Presence
sections and never grew with them; `docs/CONFIGURATION.md § What a reload applies` already promises the fix.

- `app/src/config_reload.cpp:38-108` — `changed_keys` covers telegram, the llm arrays, `http_mock.endpoint`, logging,
  storage, facts, `brain.*`, quiet_hours, proactive, media, the three `image.*` leaves (`:102-104`) and the two root
  scalars; nothing for `mcp.*`, `web.*`, `voice.*`, `presence.*`, `llm.min_timeout_sec`, `llm.tools.max_rounds`,
  `image.submit_timeout_sec`.
- `app/src/config_reload.cpp:35-37` — "a key the log omits would be a key the operator believes applied"; `:223-250` —
  only a key in `changed` is named, and an empty `changed` answers `ReloadResult::unchanged`.
- `lib/core/include/core/config/voice.hpp:20-41`, `web.hpp:17-29`, `presence.hpp:17-21`, `llm.hpp:102-104`,
  `image.hpp:29` — the leaves nobody compares.
- `docs/CONFIGURATION.md:195-205` — "every other key | Restart-only — refused with one Info naming the key";
  `docs/RUNTIME.md:565-582`.
- `lib/domains/tools/src/providers/mcp_provider.cpp:212-229` and `app/src/wiring/web_ingest.cpp:61,68-80` — the
  refresh thread and the poll keep the client and the feed list the start built.
- `app/tests/config_reload_test.cpp:167,189` — the restart-only cases cover `telegram.phone` and `llm.providers` only;
  `docs/e2e/configuration.md:142-155` (E2E-CONFIG-10) edits one provider key.

## Acceptance Criteria

1. `app/tests/config_reload_test.cpp` gains a case per omitted section — `mcp.enabled`, `web.feeds`, `voice.enabled`,
   `presence.defer_replies`, `llm.tools.max_rounds`, `image.submit_timeout_sec` — each answering
   `ReloadResult::restart_only`, the key named and the value in no captured line (`LogCapture`).
2. A case there: a change only in an MCP server's header value is reported as `mcp.servers`, and the value is in no
   line — the arrays compare as one key each, as `llm.providers` does, because an MCP server's headers hold secrets
   and the diff only compares.
3. No leaf of `core::Config` is left out: `llm.min_timeout_sec`, `presence.chatting_window_min`,
   `presence.deferred_max_age_hours`, the other six `voice.*` keys, `web.enabled`, `web.fetch_timeout_sec`,
   `web.max_body_bytes`, `web.dedup_minutes` and `mcp.servers` are named too, and a case whose two documents differ in
   every key of the four sections and the three scattered leaves finds each dotted key named once. The leaf list moves
   to `app/src/config_diff.cpp` with its private header `app/src/config_diff.hpp` — one file for the diff, beside the
   watcher — listed in `app/CMakeLists.txt`. `docs/CONFIGURATION.md § What a reload applies` needs no change.
4. `docs/e2e/configuration.md` E2E-CONFIG-10 (the restart-only case; E2E-CONFIG-09 is the applied one) gains to its
   Action a rewrite of `mcp.enabled` and to its Assert one `Info` naming `mcp.enabled` with
   `config_reload_total{result="restart_only"} += 1`; `config_10_restart_only` in
   `scripts/e2e_harness/process/configuration.py` performs and checks the same.
5. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make test PRESET=gcc-15-debug` plus
   `make test PRESET=msvc-debug` on Windows (a source is added to `app/CMakeLists.txt`);
   `make e2e E2E_ARGS='--only E2E-CONFIG-10'` — the target that calls the changed harness script, a built preset and
   Docker for the process case; the harness's unit tests under `scripts/tests/` run in `make lint`, inside the gate.
6. One commit: `bug(app): report mcp, web, voice and presence edits as restart-only on reload`, deleting this task file.

## Files

1. `app/src/config_reload.cpp`; the new `app/src/config_diff.hpp`, `app/src/config_diff.cpp`; `app/CMakeLists.txt`.
2. `app/tests/config_reload_test.cpp`.
3. `docs/e2e/configuration.md`; `scripts/e2e_harness/process/configuration.py`.

## Dependencies

- None. 190 (app: root clocks/sleeper/transport once, split `build_graph`) reorganises the composition root and shares
  no file with the reload watcher: no landing order either way.
- Unrelated to #8/#10; no DEBT.md marker is paid or added; nothing under ai-warevo/.github — `scripts/e2e_harness/`
  is this repository's own.

## Out of scope

- Making any of the reported keys reloadable — a live `mcp.enabled` or `web.enabled` switch: every one stays
  restart-only; only the report changes.
- The counter's honest shift (`unchanged` → `restart_only` where a key did change): no dashboard is edited.
- Watching the base file an override `extends`: the watch stays on the mode file (`app/src/config_reload.hpp:41-49`).
- The watcher's thread and its teardown: 190's.
