# 171 — docs: reconcile `min_coverage` (80 in CI, 83 in DEVELOPMENT.md) and pin it

**Status: decided, not implemented.**

## Why

The coverage gate is a pinned number by the project's own rule — "measured, then gated five points under" — and the
two places that carry it disagree. The workflows agree with each other (80) and disagree with the sentence that
documents them (83): 88 − 80 is eight points, not five. Either the gate was lowered without the page following, which
the "never lower it to pass" rule forbids unless recorded, or the page states an intended value the workflows never
carried. A maintainer cannot tell which from the tree, and `docs/ai-agents/TEST_CONTRACTS.md:15-17` ("a number in
prose is a pinned number") is unmet for the one number that decides whether a coverage regression blocks a merge.

- `docs/DEVELOPMENT.md:244-246` — "`min_coverage` in both workflows (83) stays within five points of that
  measurement" (88 %); `:247-248` — "Raise the gate with the number; never lower it to pass."
- `.github/workflows/on_pr__main.yml:116` — `min_coverage: 80`;
  `.github/workflows/on_push__main_coverage_n_pages.yml:62` — `min_coverage: 80`.
- No test under `scripts/tests/` reads either workflow file, so nothing ties the two values, or the prose, together.

## Acceptance Criteria

1. The current measurement is read from the latest `on_push__main_coverage_n_pages` run on `main` (the report under
   https://ai-warevo.github.io/smlq_sfw/coverage/, or `make coverage` on Linux) and stated in the pull request with the
   run it came from.
2. `min_coverage` in `.github/workflows/on_pr__main.yml` and `.github/workflows/on_push__main_coverage_n_pages.yml` is
   set to the measurement minus five (83 if the measurement is still 88), never lower than today's 80;
   `docs/DEVELOPMENT.md:244-246` carries the same number and the measurement in the same commit.
3. New `scripts/tests/test_ci_workflows.py`, run by `make lint` (which CI runs on every pull request), asserts that
   both workflow files carry the same `min_coverage` and that the integer appears in `docs/DEVELOPMENT.md` inside the
   "gated five points under" paragraph; it fails when its comparison is reverted to a constant. The precedent is
   `scripts/tests/test_compose.py:411-471`, a unit test that reads a checked-in config file.
4. A branch that changes one workflow's `min_coverage` to a value the other does not carry, or edits the doc's number
   alone, fails `make lint` through `test_ci_workflows.py`.
5. The gate is raised, not lowered; the pull request states the measured percentage and the run it came from.
6. The change under `.github/` needs maintainer approval before commit or push; no reusable input is added or
   changed, so there is no backward-compatibility concern.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make coverage` (Linux only — the task names
   coverage) with the new unit test under `scripts/tests/`.
8. One commit: ``docs: reconcile `min_coverage` (80 in CI, 83 in DEVELOPMENT.md) and pin it``, deleting this task
   file.

## Files

1. `.github/workflows/on_pr__main.yml`, `.github/workflows/on_push__main_coverage_n_pages.yml` — `min_coverage`.
2. `docs/DEVELOPMENT.md` — § Coverage.
3. `scripts/tests/test_ci_workflows.py` (new).

## Dependencies

- None of the other tasks change `min_coverage` or the coverage command. The measurement comes from `main`'s own
  coverage run, so the Pages workflow must have run on the current tree.
- The reusable `reusable__common__coverage_cpp23.yml` under `ai-warevo/.github` is called with the same inputs as
  today; it is unverifiable here and is not changed.

## Out of scope

- The organisation reusable's report job and the `contents: write` it makes the pull-request coverage job declare
  (`on_pr__main.yml:109-112`).
- What gcovr measures: `GCOVR_FILTERS`, `GCOVR_EXCLUDES` and `GCOVR_OPTS` (`mk/quality.mk:29-36`) are unchanged.
- The `badges` branch and the coverage badge in `README.md:7`.
