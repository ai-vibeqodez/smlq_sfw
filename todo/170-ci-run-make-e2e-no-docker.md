# 170 — ci: run `make e2e` in CI — the WireMock double needs no Docker

**Status: decided, not implemented.**

## Why

The `drive=process` cases are the executable form of `docs/RUNTIME.md`'s exit codes, `docs/CONFIGURATION.md`'s
validation refusals and the served metric families — "what only a real process shows" (`docs/E2E_SCENARIOS.md:57-59`).
They run on no runner: a regression in `app/src/app.cpp`, `app/src/cli.cpp` or `app/src/wiring/` that the fakes do not
reproduce ships green today. The stated obstacle, Docker, no longer exists in the harness, so the two sentences that
say so also mislead a maintainer reading `make help`.

- No workflow names `e2e`; `on_pr__main.yml:61` is `test_cmd: make test && make smoke`;
  `app/tests/e2e/CMakeLists.txt:1-4` — the targets are `EXCLUDE_FROM_ALL`, "neither `make test` nor the gate's tests
  build or run it".
- 51 cases carry `Tag: [auto-e2e] · drive=process` in `docs/e2e/*.md` (configuration 13, observability 14, runtime-cli
  10, llm-reply 9, providers 2, web 2, mcp 1); 44 are registered in `scripts/e2e_harness/process/*.py`.
- `mk/e2e.mk:2` — "It needs a built preset and Docker for the process cases"; `Makefile:87` — "(on demand; Docker
  for the double)".
- `scripts/e2e_harness/support.py:257-263` — `class WireMock: … served from the checked-in mappings by a local HTTP
  server: no Docker, no published port.`; `docker` appears nowhere under `scripts/e2e_harness/`; `support.py:28`
  still lists "no Docker" as a `HarnessError` cause.
- What the cases need (`support.py:41-58`): the built e2e binaries, `dist/<preset>/bin/smlq_sfw` (installed by
  `make build`, which `make test` runs), ports 8080 and 9090 free; `process/llm_reply.py:69-73` (`E2E-LLM-05`) waits
  up to 90 s for the 50 s timeout mapping.

## Acceptance Criteria

1. `mk/e2e.mk:2` says the process cases need a built preset and the installed binary, and that the double is
   `scripts/e2e_harness/support.py`'s local HTTP server; `Makefile:87` says "(on demand; the double is a local HTTP
   server, no Docker)"; the `support.py:28` docstring drops "no Docker".
2. `.github/workflows/on_pr__main.yml` and `.github/workflows/on_push__main_build.yml` gain an `e2e` job:
   `runs-on: ubuntu-26.04`, `timeout-minutes: 30`,
   `container: ghcr.io/ai-warevo/smlq_sfw/ci-cpp23:clang-22-libcxx-debug`, `make build PRESET=clang-22-libcxx-debug`
   then `make e2e PRESET=clang-22-libcxx-debug` (the `fuzz` job at `on_pr__main.yml:91-103` is the model; reuse the
   build job's `setup_cmd: make ext-deps` pattern if the container's cache needs it). No reusable input changes. The
   change under `.github/` needs maintainer approval before commit or push.
3. The job runs on every pull request and every push to `main`, prints `e2e: 175/175 selected cases passed, 0 missing,
   5 manual-live` (or the current counts) and exits 0 on today's tree; its wall time is recorded in the pull request.
4. A branch that makes `E2E-CONFIG-01`'s expectation false (for example a changed exit code for a refused config)
   fails the job and names the case id.
5. A branch that adds an `[auto-e2e]` case with no implementation fails the job with `MISSING` (the strict mode of
   `scripts/e2e.py:236-237`).
6. `docs/DEVELOPMENT.md` § Build loop (`:118-120`) and `docs/E2E_SCENARIOS.md` § The `make e2e` contract (`:66`) say
   the suite runs on every pull request, strict, and stays out of `local-gate`.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make e2e PRESET=clang-22-libcxx-debug` (the
   target that calls the harness) passes with the unit tests under `scripts/tests/`; `make test PRESET=gcc-15-debug`,
   and `make test PRESET=msvc-debug` on Windows (the diff touches `Makefile` and `mk/`).
8. One commit: ``ci: run `make e2e` in CI — the WireMock double needs no Docker``, deleting this task file.

## Files

1. `mk/e2e.mk`, `Makefile` (the `make e2e` help line), `scripts/e2e_harness/support.py` (two docstrings).
2. `.github/workflows/on_pr__main.yml`, `.github/workflows/on_push__main_build.yml` — the `e2e` job.
3. `docs/DEVELOPMENT.md`, `docs/E2E_SCENARIOS.md`.

## Dependencies

- 168 is the text-only coverage check: independent; this task is the stricter, binary-backed form.
- 183 (build: e2e object libraries) changes how `app/tests/e2e/CMakeLists.txt` compiles the binaries this job runs:
  independent, but one rebases on the other.
- The CI image must carry Python 3 (`docs/DEVELOPMENT.md:16-17` says it does); the reusable workflows under
  `ai-warevo/.github` are not changed and are unverifiable here.
- If the cold job proves over budget, it gains a paths filter (`app/**`, `lib/**`, `scripts/e2e_harness/**`,
  `docs/e2e/**`, `tools/wiremock/**`) rather than being dropped.

## Out of scope

- Moving `make e2e` into `local-gate` — it stays on demand there (`docs/E2E_SCENARIOS.md:66`).
- The organisation reusable's `apt_packages` for the sanitizer job (`on_pr__main.yml:80`).
- The 50 s wait of the timeout mapping (`docs/LOCAL.md:120`): the case keeps its real deadline.
