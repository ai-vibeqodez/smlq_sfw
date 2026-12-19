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
