# 167 — ci: fail the pull request that adds a C++ file with no `@file` block

**Status: decided, not implemented.**

## Why

`docs/CODING_CONVENTIONS.md:122` makes the `/** @file */` block mandatory for every `.hpp` and `.cpp` under `app/` and
`lib/` "because `make docs` fails on a file that has none" — and that is the one enforcement, a job that runs after
merge. A pull request that adds a header without its block is green; on merge the `pages` job fails, the API
reference, the coverage report and the site index all stay stale until a follow-up lands, and the failure reads as the
push's rather than the pull request's. The same holds for any new Doxygen warning.

- `mk/quality.mk:92-99` — the guard lives only inside the `docs` recipe (`DOCS_FIND` at `:49`, the `grep -q "@file"`
  loop at `:95`, the failure at `:96`).
- `scripts/` holds no `@file` check: neither `docs_check.py` nor `lines_check.py` looks for the block, and
  `on_pr_push__main_docs.yml:28-42` runs `docs-check` and `lines-check` only.
- `mk/local.mk:64-72` — `local-gate` does not run `make docs` either, so a contributor who runs the full gate still
  ships a blockless header.
- `on_push__main_coverage_n_pages.yml:108-109` — the only CI run of `make docs`, in the `pages` job on push to
  `main`; the three publishes that follow it (`:111`, `:121`, `:131`) carry no `if: always()` and are skipped when it
  fails.
- `Doxyfile:25` `WARN_AS_ERROR = FAIL_ON_WARNINGS`; `:33` `FILE_PATTERNS = *.cpp *.hpp …`.

## Acceptance Criteria

1. New `scripts/file_blocks_check.py`, the shape of `scripts/lines_check.py`: every `*.cpp` and `*.hpp` under `app/`
   and `lib/` must contain `@file`; it prints `path: no @file block` per offender and exits 1. Its file set is exactly
   `DOCS_FIND`'s (`mk/quality.mk:49`) so the check and the generator agree.
2. `mk/quality.mk` gains `file-blocks-check` on the `.PHONY` line and as a target calling the script; `make docs`
   depends on it instead of its inline loop, so the recipe shrinks and its behaviour is unchanged.
3. `.github/workflows/on_pr_push__main_docs.yml` gains a third job, `file-blocks-check`, running
   `make file-blocks-check` in the shape of `lines-check` (`:36-42`). The change under `.github/` needs maintainer
   approval before commit or push.
4. New `scripts/tests/test_file_blocks_check.py`: a temporary tree with one blockless `.hpp` exits 1 naming it, a tree
   of block-carrying files exits 0, and the test fails when the script's exit status is reverted to 0.
5. A pull request adding `lib/core/include/core/anything.hpp` without a `/** @file */` line fails the
   `file-blocks-check` job; adding the block passes it.
6. `make docs` still fails on the same tree and on the same file set (the `DOCS_FIND` list); `make local-gate` output
   is unchanged.
7. `make file-blocks-check` runs with `python3` only — no PRESET, no Doxygen — in under 5 s.
8. `docs/DEVELOPMENT.md` § Build loop and `AGENTS.md` "Task loop at a glance" gain one line each (AGENTS.md stays
   within its 130-line router ceiling); the `make help` line for `make docs` (`Makefile:66`) lists the target;
   `docs/DEVELOPMENT.md` states that CI runs the block guard on pull requests and Doxygen itself on `main`.
9. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make file-blocks-check` and `make docs` (the
   targets that call the script) and `python3 -m unittest scripts/tests/test_file_blocks_check.py` pass; `make test
   PRESET=gcc-15-debug`, and `make test PRESET=msvc-debug` on Windows (the diff touches `Makefile` and `mk/`).
10. One commit: ``ci: fail the pull request that adds a C++ file with no `@file` block``, deleting this task file.

## Files

1. `scripts/file_blocks_check.py` (new), `scripts/tests/test_file_blocks_check.py` (new).
2. `mk/quality.mk` (the `file-blocks-check` target, the `docs` recipe), `Makefile` (the `make docs` help line).
3. `.github/workflows/on_pr_push__main_docs.yml` — the `file-blocks-check` job.
4. `docs/DEVELOPMENT.md`, `AGENTS.md`.

## Dependencies

- 166 adds `rules-check`/`debt-check` to the same workflow: independent, but one rebases on the other; separate jobs,
  each with its own required status check id.
- No reusable workflow is called or changed.

## Out of scope

- Doxygen warnings on pull requests: installing Doxygen 1.18 in the docs job (the 8-line tarball-plus-SHA-256 recipe
  at `on_push__main_coverage_n_pages.yml:99-106`) is a follow-up if the maintainer accepts the download per docs job.
- Broadening the file set beyond `.cpp`/`.hpp`: the rule at `docs/CODING_CONVENTIONS.md:122` names those two, and
  `DOCS_FIND` is the set Doxygen's own guard reads.
