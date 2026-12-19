# 173 — make: `make help` lists 9 of 17 `local-quick` domains; `sha256` is refused

**Status: decided, not implemented.**

## Why

`make help` is the documented way to find targets (`docs/DEVELOPMENT.md:85`, "make help lists them by zone"), and the
inner loop is the first command a new contributor runs. Its `local-quick` line names nine domains while the variable
that validates `DOMAIN` holds seventeen: eight domains — including three of the four trust-boundary modules (`web`,
`mcp`, `tools`) — are invisible there. The variable itself omits `sha256`, a registered domain with a test binary
and a label, so one binary cannot be targeted with `local-quick` at all and a contributor falls back to the full
`make test`. The "Ways to run" block omits `local-swap`, a documented target, and prints `make local-run` twice.

- `Makefile:81` — `core|platform|qr|telemetry|llm|storage|channel_tg|brain|app` (9 names); `mk/local.mk:47` —
  `QUICK_DOMAINS` holds 17; `:49-52` fails the make on any other `DOMAIN`.
- Missing from the help line: `comfy`, `http`, `speech`, `web`, `character_spec`, `mcp`, `tools` — each a registered
  domain (`lib/infra/comfy/CMakeLists.txt:4`, `lib/infra/http/CMakeLists.txt:1`, `lib/infra/speech/CMakeLists.txt:1`,
  `lib/infra/web/CMakeLists.txt:5`, `lib/infra/character_spec/CMakeLists.txt:23`, `lib/infra/mcp/CMakeLists.txt:5`,
  `lib/domains/tools/CMakeLists.txt:1`).
- `QUICK_DOMAINS` omits `sha256`: `lib/shared/sha256/CMakeLists.txt:1-6` registers the domain with
  `tests/sha256_test.cpp`, `cmake/aw_smlq_sfw__domain_tests.cmake:27` labels its cases `sha256`, and
  `make local-quick DOMAIN=sha256` stops at `mk/local.mk:51`.
- `Makefile:93-99` omits `local-swap` (`mk/local.mk:26-27` `.PHONY`, `:175-181` recipe; `docs/LOCAL.md:40`, `:43-51`
  document it); `make local-run` is printed at `Makefile:83` and `:108`.

## Acceptance Criteria

1. `mk/local.mk:47` lists `sha256` in `QUICK_DOMAINS`; `make local-quick DOMAIN=sha256 PRESET=clang-22-libcxx-debug`
   builds `sha256_tests` and runs its cases (exit 0).
2. `Makefile:81` prints the list from the variable, not a second hand-kept copy —
   `$(subst $(space),|,$(QUICK_DOMAINS))` with `space := $() $()` defined beside the root inputs — so the two cannot
   drift; `make help` prints all 18 names.
3. `Makefile:93-99` gains `make local-swap` after `make local-docker-mock` ("Dev GPU swap: Qwen4 and ComfyUI behind
   llama-swap, bot on the host") and drops the duplicate `make local-run` line at `:108` (the developer-loop one at
   `:83` stays); `make help` prints `local-swap` once and `local-run` once.
4. New `scripts/tests/test_local_quick.py`, run by `make lint`: parses `QUICK_DOMAINS` from `mk/local.mk`, asserts every
   name is an `aw_smlq_sfw__add_domain(<name>` call under `lib/` or `app`, and that `make help`'s output contains each
   name; it fails when a new `aw_smlq_sfw__add_domain(foo …)` is added without `foo` in `QUICK_DOMAINS`, and when the
   help line is reverted to a hand-kept list that lacks a domain.
5. An unknown `DOMAIN=nope` still fails at parse time with the `is not one of:` message — unchanged behaviour.
6. `docs/DEVELOPMENT.md` § Build loop and `docs/skills/TASK_LOOP.md:9` need no edit: they name `brain` as the example.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`;
   `python3 -m unittest scripts/tests/test_local_quick.py` (the new script test; `make lint` runs it); `make test
   PRESET=gcc-15-debug`, and `make test PRESET=msvc-debug` on Windows (the diff touches `Makefile` and `mk/`).
8. One commit: ``fix(make): `make help` lists 9 of 17 `local-quick` domains; `sha256` is refused``, deleting this task
   file.

## Files

1. `Makefile` — the `local-quick` help line (derived), the "Ways to run" block, the `space` definition.
2. `mk/local.mk` — `QUICK_DOMAINS`.
3. `scripts/tests/test_local_quick.py` (new).

## Dependencies

- None of the other tasks edit `QUICK_DOMAINS`. 168 and 170 edit other `make help` lines (`make e2e`, the new
  `e2e-coverage-check`): independent, but one rebases on the other.
- No reusable workflow is called or changed.

## Out of scope

- The eight fixed-name temporary directories behind each binary's `RESOURCE_LOCK`
  (`cmake/aw_smlq_sfw__domain_tests.cmake:21-26`, a `ponytail`): not a `local-quick` concern.
- `docs-check`'s target coverage: `local-swap` is already named in `docs/LOCAL.md`.
- Renaming `make help`'s zones or the targets themselves.
