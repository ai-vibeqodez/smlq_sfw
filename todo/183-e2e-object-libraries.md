# 183 — build: compile the e2e suite's shared test sources once, not per target

**Status: decided, not implemented.**

## Why

`smlq_sfw_e2e_tests` lists 44 sources; 36 of them are the test files their own domain and app test targets already
compile, straight into those binaries — no object library exists in the tree. Every preset builds the test binaries,
and the lint step builds `all` and the e2e targets in its own tree with clang-tidy on every translation unit, so each
shared TU is compiled and linted twice there, and `make e2e` compiles it once more in the working tree. A cold lint
tree (CI, a fresh clone, a toolchain bump) pays 36 compile-plus-tidy passes for object code the gate never runs, and
an edit to any of them is linted twice before each commit. The saving is bounded by those 36 TUs' time — four
`channel_tg` cases include `td/telegram/td_api.h` directly — and is measured as the gate's wall time.

- `app/tests/e2e/CMakeLists.txt:55-110` — the 44 sources, 36 shared (`:66-109`): 13 in
  `lib/domains/brain/CMakeLists.txt:35-70`, 5 in `lib/domains/channel_tg/CMakeLists.txt:39-66`, 10 in
  `app/CMakeLists.txt:72-91`, one to three each in `tools`, `speech`, `web`, `comfy` and `telemetry`.
- `cmake/aw_smlq_sfw__domain_tests.cmake:7` — `add_executable(${DOMAIN_NAME}_tests ${ARG_TEST_SOURCES})`; no
  `OBJECT` library anywhere in the tree.
- `CMakeLists.txt:54` (`include(CTest)`), `mk/quality.mk:14` and `scripts/lint.py:112` — the lint tree builds `all`
  plus the e2e targets; `.clang-tidy:4-5` — every check, warnings as errors.
- `lib/domains/channel_tg/tests/test_outbound_photo.cpp:16` and `tests/test_connection.cpp:11` — the heavy headers
  the duplicated TUs carry; `CMakeLists.txt:40-41` — a TDLib binary's link is the slow step.
- `scripts/e2e.py:58-72` — the runner selects cases by their `E2E-…` tag, so the binary may hold more cases than it
  runs.

## Acceptance Criteria

1. `aw_smlq_sfw__add_domain_tests` compiles each domain's `TEST_SOURCES` into an OBJECT library
   (`${DOMAIN_NAME}_test_objects`, with the include directories and the dependencies the test target has today) and
   links it into `${DOMAIN_NAME}_tests`; `smlq_sfw_app_tests` gets the same in `app/CMakeLists.txt`.
2. `smlq_sfw_e2e_tests` lists only its eight native files and links those object libraries; `smlq_sfw_e2e_support`
   and `smlq_sfw_e2e_app` are unchanged. If whole-domain objects clash at the e2e link or lengthen its TDLib link,
   the fallback is an object library per domain holding only the shared subset — criteria 3–5 hold either way.
3. In the lint tree's `build/clang-22-libcxx-lint/compile_commands.json` each of the 36 shared sources appears once
   (twice today).
4. `smlq_sfw_e2e_tests --list-tests` still names every `E2E-*` case of `docs/E2E_SCENARIOS.md`; `scripts/lint.py`'s
   "every source is in a target" check passes (the object libraries are in `all`); `ctest` discovers the same cases
   per binary; `make e2e` builds and runs, and the runner's own tests under `scripts/tests/` stay green.
5. Measure: `make local-gate` wall time before and after on a clean lint tree, and the lint tree's TU count.
6. `docs/DEVELOPMENT.md` § lint (and `docs/E2E_SCENARIOS.md` if it describes the e2e binary's sources) say the
   shared test sources are compiled once. No `docs/e2e/` case changes.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. `make test PRESET=gcc-15-debug`, and on Windows `make test PRESET=msvc-debug` — the diff touches CMake.
9. One commit: `perf(build): compile the e2e suite's shared test sources once, not per target`, deleting this task
   file.

## Files

1. `cmake/aw_smlq_sfw__domain_tests.cmake`, `app/CMakeLists.txt`, `app/tests/e2e/CMakeLists.txt`.
2. Docs: `docs/DEVELOPMENT.md`, `docs/E2E_SCENARIOS.md` if it names the e2e binary's sources.

## Dependencies

- 170 (ci: run `make e2e` in CI) runs the binaries this task changes the build of, and 168 (ci: the `[auto-e2e]`
  catalog coverage check) reads their case lists — land before 170 or together with it; 166 and 172 are unaffected.
- No C++ change: nothing to rebase in 175–182. Not a #8/#10 matter; no `docs/DEBT.md` marker is paid.

## Out of scope

- The lint tree's own second compilation of every TU — inherent to the clang-22 preset — and compiler caching.
- Running the e2e suite in the gate or in CI (170), and any change to which cases the e2e binary runs.
- The `tests/fuzz/` targets and the `SMLQ_FUZZ` preset.
