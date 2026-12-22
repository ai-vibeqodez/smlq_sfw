# 158 — docker: set a stop grace period that covers the bot's own shutdown budget

**Status: decided, not implemented.**

## Why

`docker compose down`, or an image bump, while the husband's message is being answered: SIGTERM arrives, the root
calls `orchestrator->stop()`, the lane is inside `co_await worker_.run(...)` for a 45-s generation on a slow server,
and nothing can shorten it — the transport's request in flight finishes first, and the channel then takes two more
bounded steps of 3 s. Ten seconds in, Docker sends SIGKILL: TDLib never gets its `close`, the trace writer's queue is
lost, the last log line is `app: shutdown initiated`, and the container exits 137 — outside the exit contract, where
a supervisor with a longer stop timeout would have earned `0`. The worst case adds up to about a minute (45 s + 10 s
+ 6 s), none of it under the 10 s the shipped graph gives. The decisive evidence:

- `docker/compose.yml:50-83` — the `smlq_sfw` service declares `restart`, volumes, a healthcheck and
  `deploy.resources`, and no `stop_grace_period`; neither does `docker/compose.prod.yml`, and no Dockerfile sets
  `STOPSIGNAL` or an init. Docker's default grace is 10 s.
- `app/src/runtime.cpp:156-203` — the stop sequence; `:164` `graph->orchestrator->stop()` and `:182`
  `graph->channel->stop().wait()` block the main thread.
- `lib/domains/brain/include/brain/handler.hpp:201-218` — `HandlerRunner::stop()` cancels, then `tasks_.wait()`: the
  lane is joined for as long as the turn's current await takes.
- `lib/infra/llm/src/llama_client.cpp:185-196` — `try_generate` reads `cancel` only before an attempt; the curl in
  flight runs to `total_timeout{45000}` (`lib/infra/llm/include/llm/llama_client.hpp:60`).
- `lib/domains/channel_tg/src/channel/tg_channel_factory.hpp:43` and `tg_channel_loop.cpp:192-224` — two steps of
  3 s; `lib/infra/comfy/include/comfy/comfy_client.hpp:68` — a photo job's abandon is two requests of up to 5 s.
- `docs/RUNTIME.md:92` (exit 0 on SIGINT/SIGTERM) and `:540-563` (the shutdown order); no page under `docs/` names
  a grace period.

## Acceptance Criteria

1. `docker/compose.yml`'s `smlq_sfw` service carries `stop_grace_period: 90s` — the base every mode merges.
2. The Compose check behind `make ci-docker-check` (`scripts/compose.py check`) fails the bot service when the key is
   absent, with a unit case under `scripts/tests/`.
3. `docs/DOCKER.md` and `docs/DEPLOYMENT.md` state the grace period and the budget it covers — a generation's 45 s,
   the two 3-s channel steps, the abandon requests — and that a deployment under systemd or raw Docker benefits only
   with a stop timeout of its own.
4. `docs/RUNTIME.md` § *Startup and shutdown* names the Compose default as the reason.
5. `docs/e2e/runtime-cli.md` gains a `[manual-live]` case beside E2E-CLI-04: a stop during a generation (the `mock`
   profile) ends with `app: shutdown complete` and exit 0.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`. `scripts/compose.py` changes, so also run every
   target that calls it — `make ci-docker-check` and the `local`, `local-docker`, `local-mock`, `local-docker-mock`
   and `prod` run targets — and its unit tests under `scripts/tests/` (`make lint` runs them, so the gate covers
   them).
7. One commit: `fix(docker): set a stop grace period that covers the bot's own shutdown budget`, deleting this task
   file.

## Files

1. `docker/compose.yml`.
2. `scripts/compose.py` (the check) and `scripts/tests/test_compose.py`.
3. `docs/DOCKER.md` (the list of what the check fails), `docs/DEPLOYMENT.md`, `docs/RUNTIME.md`,
   `docs/e2e/runtime-cli.md`.

## Dependencies

- Edits `docker/compose.yml` and `scripts/compose.py`, which 174 (compose: bot image tag follows VERSION,
  ci-docker-check compares) also edits: independent — rebase whichever lands second.
- No change under ai-warevo/.github: the workflows already run `make ci-docker-check`.
- Independent of 154 (the PostgreSQL cutover); pays no DEBT marker (`tg_channel_factory.hpp:42`, the fixed 3 s,
  stays).

## Out of scope

- Bounding the join in `HandlerRunner::stop()`: a wait that returns with a lane still running is the use-after-free
  the shutdown order exists to prevent.
- Shortening the generation's 45 s deadline or the channel's two 3 s steps.
- An init process or a different stop signal in the image; systemd unit files or another supervisor's timeout.

## Plan (drafted 2026-12-22 — not approved, postponed by the owner)

Recorded by the coordinator so the plan survives until the task is taken up. **The plan gate has not passed**:
nothing below is approved, and no code has been changed. Before any implementation: re-verify every `file:line`
against the current `main` (the evidence was read at `f24116a8`), settle the open questions with the owner, and get
his approval of the plan.

- Postponed on 2026-12-22: the owner has no real configs and no GPU at hand (his words), and the run targets also
  need a QR login (the plan's finding), so the five run targets of criterion 6 and the `[manual-live]` case of
  criterion 5 cannot be run where they must be. The task waits until he has them; whether the planner's stand-in
  for the run targets (its Q1) is acceptable is to be asked again then — do not assume it.
- Still open — the coordinator's finding, verified on the host, which supersedes the plan's "changes nothing under
  `local-docker*` … untested here": the development container runs `bash` as PID 1
  (`docker/compose.local.yml:12-14`), which ignores SIGTERM (`docker stop -t 5` waits the whole grace period and the
  container exits 137), so the key in the base file makes `make local-down` under `local-docker*` wait up to 90 s
  instead of 10 s. Recommended: an override `stop_grace_period: 10s` in `docker/compose.local.yml`, the base
  keeping `90s`. Accepting it means re-planning, with the owner, the plan's lines on what no file under `docker/`
  names, its "in no other file under `docker/`" pin and its presence-only `check()` — the override would hide a
  dropped base key in every local render.
- The coordinator's decision on the planner's Q2 (the page `docs/e2e/runtime-cli.md` is at its 200-line ceiling):
  join the ≈ 12 soft-wrapped continuation lines — whitespace only — and leave the ceiling alone. The owner may
  overturn it.

### The planner's plan (verbatim but for the Russian half of its six template headings — docs are English-only, `docs/CODING_CONVENTIONS.md:116`)


1. **Essence** — the task's premises hold; only `app/src/runtime.cpp` drifted: the stop sequence is `:160-208`, `orchestrator->stop()` is `:168` and `channel->stop().wait()` is `:188` (the task says 156-203/164/182).
   - (1) `docker/compose.yml:50-83` carries no `stop_grace_period`, no file under `docker/` names it, and `docker/Dockerfile.prod:56` is an exec-form ENTRYPOINT (the binary is PID 1; no `STOPSIGNAL`, no init). `scripts/compose.py:93` puts `compose.yml` first in every vector, so `base`, `local`, `local-wiremock` + `profiles/mock.yml`, `prod` + its fragments and `swap` all merge it — proven on a scratch copy: one key renders `"stop_grace_period": "1m30s"` on `smlq_sfw` alone in all five modes.
   - (2) The main thread runs the stop (`runtime.cpp:137-208`); `HandlerRunner::stop()` (`handler.hpp:201-218`) drains, cancels, then `tasks_.wait()` (`:217`) joins the lane for as long as its current await takes — a buffered generation's curl reads its token only before an attempt (`llama_client.cpp:186`, `total_timeout{45000}` `llama_client.hpp:60`); `channel->stop()` joins the receive loop whose `shutdown_step()` spends two × 3 s (`tg_channel_factory.hpp:43`, `tg_channel_loop.cpp:199-224`).
   - (3) Worst case at the shipped defaults, in order: lane ≤ 45 s → `tools->stop()` = an MCP list in flight ≤ 5 s + a photo job's abandon 2 × 5 s (`mcp_client.hpp:52`, `comfy_client.hpp:68`, `comfy_client.cpp:267-278`) → `mcp->stop()` = call ≤ 10 s + 2 s child grace (`config/mcp.hpp:38`, `stdio_transport.cpp:33`) → channel ≈ 6.1 s ≈ **78 s**. Embeddings (10 s, `llama_client.hpp:80`), a tool call (10 s, `tool.hpp:78`) and a streamed reply (≤ 30 s: `completion_stream.cpp:41` aborts at the next event) sit inside the 45 s; a synthesis stops at the next frame (`wyoming_tts_client.cpp:102`). So 90 s covers the defaults with ≈ 12 s to spare and is no cover for a photo download hanging to its 60 s (`comfy_client.hpp:66`) or a raised `mcp.*.call_timeout_sec` (max 600) — the criterion fixes 90 s either way; the plan only states it.
   - (4) SIGTERM → `on_signal` (`signals.cpp:45-53`) → the stop sequence → `app: shutdown complete` (`runtime.cpp:208`) → exit 0 (`RUNTIME.md:92`); a second signal kills at once (`:143-146`); Compose's documented default is 10 s, then SIGKILL (137) — confirmed against the compose-spec.
   - (5) `check()` (`compose.py:152-226`) renders 16 combinations (one more with `--swap`), prints `ERROR: scenario=… brain=… embed=…: <what>` per failure on stderr and exits 1, else `COMPOSE OK (16 combinations)` and 0 (2.5 s here, no secrets). `scripts/tests/test_compose.py` exists (unittest via `importlib`; `CheckTests` patch `render` with the scripted `model()` `:48-57`, `ScenarioFileTests` read file text, `MakeTargetTests` run `make -n`), run by `make lint` (`mk/quality.mk:78`).
   - (6) Pins AC 5 moves: `scripts/tests/test_e2e.py:29` `182 cases:` → 183 and `:30` `6 manual-live` → 7; `test_e2e_catalog.py:1` and `:49` 182 → 183, `:51` and `:90` 6 → 7 (`:50` 176 and `:89` 175 stay); the page's row `docs/E2E_SCENARIOS.md:93`; and `docs/e2e/runtime-cli.md` is exactly 200 lines — the ceiling (`docs_check.py:91`). The long generation exists: marker `LLM_TEST_TIMEOUT` holds the completion 50 s (`tools/wiremock/mappings/chat-completions-timeout.json:15`, `LOCAL.md:120`); `llm.use_mock` only swaps endpoints (`graph.cpp:149-171`). A `[manual-live]` case is `drive=telegram-live` with an **Auto-blocked:** line (`test_e2e_catalog.py:59-60`, `docs_check.py:112-114`), as CLI-05 and CLI-12 are.
   - (7) Callers: `mk/ci.mk:49`; `mk/local.mk:10-15` (`local` `:171`, `local-docker` `:190`, `local-mock` `:199`, `local-docker-mock` `:205`, plus swap/down/logs/shell/config); `mk/prod.mk:5` (`prod` `:15`, prod-down/…/config). All five run targets go on into `make local-run` with an `app/config.<mode>.json` that exists only as the owner's untracked file (`.example`: `api_id: 0`, `YOUR_API_HASH`) and a QR login; `local`, `local-docker` and `prod` also need the NVIDIA runtime and the 36-GB model — none can start here. Their Compose half is a render (`make local-config`, `make prod-config`, `compose.py run --scenario=local --mock config`) and their argv is pinned by `MakeTargetTests`.
   - (8) `make ci-docker-check` runs from this repo's `.github/workflows/on_pr__main.yml:71` and `on_wfd__release.yml:68`; nothing under `ai-warevo/.github`. `git log e1fdd9c1..HEAD -- docker/compose.yml scripts/compose.py scripts/tests/test_compose.py` is empty (nothing changed since the task landed with PR #12) — no evidence moved; 174 is still open on the same three files.

2. **Approach** — one key on the bot in the base file, a presence rule in `check()`, the docs, one `[manual-live]` case. Rejected: `down -t`/`--timeout` in `mk/` (the gcc-15 row, and it misses `up`'s recreate on an image bump and an operator's plain `docker compose down`); checking the exact value `"1m30s"` (couples the check to the runner's Compose version); `init:`/`STOPSIGNAL` (out of scope, lengthens nothing); an `[auto-e2e]` process case (the criterion names manual-live; `support.py:186` could signal, but it adds a 50-s wait and a harness step); raising `MAX_E2E_LINES` (weakening a check).

3. **Changes**
   - `docker/compose.yml:54`: after `restart: unless-stopped`, `stop_grace_period: 90s` with a 3-line why-comment (the budget, the 10-s default, exit 137).
   - `scripts/compose.py`: the docstring (`:15-19`) names the rule; in `check()`, after the healthcheck/profile loop (`:178-189`): `if not services.get(BOT, {}).get("stop_grace_period"): failures.append(f"{label}: {BOT} has no stop_grace_period; Docker's 10 s default cuts its own shutdown short")` — the swap render shares the base file, so it is not repeated there. Verified on a scratch copy: green with the key, exit 1 in every combination without it.
   - `scripts/tests/test_compose.py`: `model()` `:54` gives the bot `"stop_grace_period": "1m30s"`; `CheckTests` (after `:390`) gain "absent in every render → `check() == 1`, stderr names `scenario=base brain=none embed=none: smlq_sfw has no stop_grace_period`" and "dropped by the `prod` renders only → the failure names `scenario=prod`"; `ScenarioFileTests` (after `:473`): `stop_grace_period: 90s` is in `docker/compose.yml` and in no other file under `docker/`.
   - `docs/DOCKER.md`: a paragraph after `:16` (the period, the ≈ 78 s budget, the two ceilings it does not cover, that it applies to the release image) and one after `:91` adding the rule to what `make ci-docker-check` fails — `:91` itself stays byte-identical (174's AC 7).
   - `docs/DEPLOYMENT.md`: a paragraph after `:75` — the period and the budget (a generation's 45 s, the two 3-s channel steps, the abandon requests); `make prod-down`, `make prod` over a bumped image and `docker compose stop` wait it; systemd (`TimeoutStopSec=`) or raw Docker (`docker run --stop-timeout`, `docker stop -t`) benefit only with a stop timeout of their own.
   - `docs/RUNTIME.md`: a paragraph after `:563` — the sequence runs on the main thread for as long as the lane's await (≤ 45 s) plus the bounded steps, bracketed by `app: shutdown initiated` (`runtime.cpp:147`) and `app: shutdown complete` (`:208`); Docker's 10-s default would SIGKILL it (137 for the table's 0), which is why `docker/compose.yml` sets `stop_grace_period: 90s` — link `[DOCKER § Compose services](DOCKER.md#compose-services)`.
   - `docs/e2e/runtime-cli.md`: `E2E-CLI-14` after `:75`, `[manual-live] · drive=telegram-live`, sources RUNTIME § Exit codes and § Startup and shutdown. Setup: `make local-mock`; the husband's message carries `LLM_TEST_TIMEOUT`. Action: once the double holds the turn's `POST /v1/chat/completions` (`curl -s http://127.0.0.1:8080/__admin/requests`), `kill -TERM $(pgrep -f 'dist/.*/bin/smlq_sfw')`, wait up to a minute. Assert: `exit: == 0` (`echo $?` after `make local-mock` returns); `log: app: shutdown initiated` then `app: shutdown complete`; `reply:` nothing after the signal. Auto-blocked: a signal timed by hand inside one request in flight. Room: join ≈ 12 soft-wrapped continuation lines (`:9-17`, `:29`, `:46-48`, `:66-69`, …) — whitespace only, ≤ 200 lines.
   - `docs/E2E_SCENARIOS.md:93` "What it pins" + ", and a stop that lands inside a generation"; the pins of 1(6); delete `todo/158-compose-stop-grace-period.md`.

4. **Checks** — `python3 -m unittest scripts/tests/test_compose.py scripts/tests/test_e2e.py scripts/tests/test_e2e_catalog.py` → `make docs-check` → `make ci-docker-check` (`COMPOSE OK (16 combinations)`; then the red proof: the key commented out → exit 1 with that line, restored) → `make local-config`, `make prod-config`, `python3 scripts/compose.py run --scenario=local --mock config | grep stop_grace_period` (`1m30s` on the bot), `make -n local local-docker local-mock local-docker-mock prod` → `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`. No C++ diff: no asan/tsan/fuzz and no gcc-15 row from TASK_LOOP's table. Before the push, step 7: `make test PRESET=gcc-15-debug && make asan && make tsan`. One commit: `fix(docker): set a stop grace period that covers the bot's own shutdown budget`.

5. **Out of scope, risks, questions** — Not touched: the join in `HandlerRunner::stop()`, the 45-s/3-s constants, init/STOPSIGNAL, systemd units, `Makefile`/`mk/` (`Makefile:77` lists rules as examples already without the healthcheck one), `GUARDRAILS.md`, `../.github`. Risks: 174 rebases onto this (the same three files; additions at different anchors, trivial); the period changes nothing under `local-docker*`, where PID 1 is `bash` (`compose.local.yml:12-14`; an interactive shell ignores SIGTERM — untested here), so the docs name `prod` and raw Docker; 90 s is no cover for the two ceilings (said in DOCKER.md). Decisions he may overturn: presence-only + the text pin; DOCKER.md says what 90 s does not cover; the case signals the host-run bot, not a container. Q1: none of the five run targets can start here (your `app/config.<mode>.json` and QR login; GPU and the 36-GB model for three of them) — is `make -n` argv + each mode's `config` render + `ci-docker-check` an acceptable stand-in? Rec: yes. Q2: AC 5's page is at its 200-line ceiling — OK to join ≈ 12 soft-wrapped lines (whitespace only)? Rec: yes.

6. **Size** — M: 10 files + the task file, no C++; nothing to compile — the gate ≈ 5 min incremental (30–45 min in a fresh worktree), step 7 ≈ 30 min.
