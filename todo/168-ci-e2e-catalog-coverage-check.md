# 168 — ci: fail a pull request whose `[auto-e2e]` case has no implementation

**Status: decided, not implemented.**

## Why

The E2E catalog is documented as an executable contract, and AGENTS.md's "Always in force" rule moves a scenario with
its behaviour change; `docs-check` enforces the page grammar in CI. The inverse — a written `[auto-e2e]` case that no
test implements — is caught only by `make e2e`, which no workflow runs. A pull request can add a case, or delete a
test's tag, and merge with the catalog silently over-claiming; the next `make e2e` on a developer's machine fails for
a reason that is already on `main`.

- `docs/E2E_SCENARIOS.md:4-6` — "an **executable specification, not prose**"; `:66-68` — `make e2e` "is strict: an
  `[auto-e2e]` case with no implementation fails the run".
- `scripts/e2e.py:160-164` — `--coverage` is the only reconciliation of catalog and tests, and it needs the built
  graph binary (`_listing`, `:53-73`; an unbuilt binary reads as "all missing").
- `scripts/docs_check.py:81-126` — `case_findings` validates the grammar of every case and nothing about an
  implementation.
- No workflow names `e2e`; `app/tests/e2e/CMakeLists.txt:1-4` — the targets are `EXCLUDE_FROM_ALL`, "neither `make
  test` nor the gate's tests build or run it".
- Today the catalog is complete — 175 `[auto-e2e]` cases in `docs/e2e/*.md`, 133 distinct `[E2E-*]` tags in test
  sources, 44 in `PROCESS_CASES` — and nothing in CI keeps it so.
- `scripts/e2e.py:5` names `scripts/e2e/registry.py`, which does not exist (the file is
  `scripts/e2e_harness/registry.py`); `:79` says "optional until task 096d lands" — the registry is populated.

## Acceptance Criteria

1. `scripts/e2e_catalog.py` gains `source_implemented(root) -> set[str]`: the `[E2E-[A-Z]+-\d{2}]` tags found in
   `*.cpp` under `app/` and `lib/`, unioned with `PROCESS_CASES` from `e2e_harness.registry`; `coverage()`
   (`:112-117`) splits complete/missing on that set.
2. `scripts/e2e.py` gains `--sources`, which makes `--coverage` use `source_implemented` instead of the binary
   listing (the listing stays authoritative when the tree is built); the docstring names the real registry and the
   `:79` comment names no pending task.
3. `mk/e2e.mk` gains `e2e-coverage-check` → `$(PYTHON) scripts/e2e.py --coverage --sources`, listed in `make help`.
4. `scripts/tests/test_e2e.py`: a temporary tree with one `[auto-e2e]` case and no tag exits 1 naming the id, the real
   tree exits 0, and the test fails when `--sources` is reverted to read nothing; the pinned counts in
   `test_a_list_prints_the_catalog_and_its_manual_cases` (`:29-30`, `180 cases:` / `5 manual-live`) move with the
   catalog, as today.
5. `.github/workflows/on_pr_push__main_docs.yml` gains a job running `make e2e-coverage-check` with `python3` only,
   no preset. The change under `.github/` needs maintainer approval before commit or push.
6. A branch that adds `### E2E-CHAT-99 — …` with `[auto-e2e]` to `docs/e2e/inbound-filter.md` and no test fails the
   job with `missing: E2E-CHAT-99`; adding a `TEST_CASE` tagged `[E2E-CHAT-99]` makes it pass.
7. A branch that strips the `[E2E-WEB-01]` tag from `lib/infra/web/tests/web_content_source_test.cpp:50` fails the
   job.
8. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make e2e-coverage-check` and `make docs-check`
   (it imports `e2e_catalog.py`) pass with the unit tests under `scripts/tests/`; `make test PRESET=gcc-15-debug`, and
   `make test PRESET=msvc-debug` on Windows (the diff touches `Makefile` and `mk/`).
9. One commit: ``ci: fail a pull request whose `[auto-e2e]` case has no implementation``, deleting this task file.

## Files

1. `scripts/e2e_catalog.py`, `scripts/e2e.py`, `scripts/tests/test_e2e.py`.
2. `mk/e2e.mk`, `Makefile` (the `make help` line).
3. `.github/workflows/on_pr_push__main_docs.yml` — the coverage job.

## Dependencies

- 170 is the binary-backed form (`make e2e` in CI): independent; this one is the text-only floor and the cheaper to
  land first, but neither order is required.
- 183 (build: e2e object libraries) changes how `app/tests/e2e/CMakeLists.txt` compiles the e2e binaries; the source
  scan reads no binary, so the two are independent.
- No reusable workflow is called or changed.

## Out of scope

- Running the `drive=process` cases in CI — 170.
- Replacing the binary listing: `make e2e --coverage` against the built graph binary stays the authoritative check.
- A tag built by a macro: none exists (every tag is a string literal in a `TEST_CASE`), and the scan does not look for
  one.
