# 166 — ci: run `make rules-check` and `make debt-check` on every pull request

**Status: decided, not implemented.**

## Why

`docs/DOMAIN_RULES.md` and `docs/DEBT.md` are generated from sources, and the only thing that fails a stale one is
`make local-gate` on the contributor's machine. A pull request opened from a host that skipped the gate (a Windows
contributor with `LINT_SKIP=1`, a docs-only edit, an agent session) merges green, and the next contributor's gate fails
on a catalog they did not touch: `rules-check: stale`, or a dangling `RULE-*` pin after a case rename. The two checks
that `docs/ai-agents/TEST_CONTRACTS.md:32-34` names as pinning the rule catalog and the debt ledger pin nothing on
`main` today.

- `mk/local.mk:64-72` — `local-gate` runs `rules-check` (line 69) and `debt-check` (line 70); nothing else runs them.
- `mk/ci.mk:24-30` — both are one text-only Python call: `gen_domain_rules.py --check`, `gen_debt.py --check`.
- `.github/` holds no `rules-check`, `debt-check`, `gen_domain_rules` or `gen_debt`: the text-only workflow runs
  `make docs-check` (`on_pr_push__main_docs.yml:34`) and `make lines-check` (`:42`); `lint_cmd` is
  `make ci-lock-check lint …` (`on_pr__main.yml:58`).
- `scripts/tests/test_gen_domain_rules.py:3-5` — the unit tests `make lint` runs use fixture trees: "the real tree is
  never read and the real `docs/DOMAIN_RULES.md` is never written".
- `docs/DEVELOPMENT.md:136-139` lists only `docs-check` and `lines-check` as CI jobs; `docs/skills/TASK_LOOP.md:10`
  still names both as gate checks.

## Acceptance Criteria

1. A branch that edits one `ponytail:` marker under `lib/` without regenerating `docs/DEBT.md` fails the
   `catalog-check` job on its pull request (`gen_debt.py --check` exits 1); the same branch passes after
   `python3 scripts/gen_debt.py` is run.
2. A branch that renames a Catch2 case `docs/DOMAIN_RULES.md` pins fails the job with `dangling references` /
   `unknown case '…'`; reverting the rename makes it pass.
3. `.github/workflows/on_pr_push__main_docs.yml` gains a `catalog-check` job modelled on `lines-check` (`:36-42`):
   `runs-on: ubuntu-26.04`, `timeout-minutes: 5`, one checkout, `make rules-check`, `make debt-check`. It runs on
   `pull_request`, `merge_group` and `push` to `main` under `permissions: contents: read` and adds no toolchain. The
   change under `.github/` needs maintainer approval before commit or push.
4. `docs/DEVELOPMENT.md` § Build loop lists `rules-check` and `debt-check` beside `docs-check` and `lines-check` as
   the checks CI runs.
5. `make local-gate` is unchanged — the gate is never narrowed.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
7. One commit: ``ci: run `make rules-check` and `make debt-check` on every pull request``, deleting this task file.

## Files

1. `.github/workflows/on_pr_push__main_docs.yml` — the `catalog-check` job.
2. `docs/DEVELOPMENT.md` — § Build loop names the third CI check.

## Dependencies

- 167 adds the `@file` guard to the same workflow: independent, but one rebases on the other; land them as separate
  jobs so each keeps its own required status check id (`on_pr_push__main_docs.yml:36` states the pattern).
- No reusable workflow is called or changed; nothing under `ai-warevo/.github` is read.

## Out of scope

- Running `make docs` (Doxygen) on pull requests — 167 covers the `@file` half; the Doxygen warnings stay on `main`.
- Moving either check into the reusable build job's `lint_cmd` — that would change a reusable input for no gain.
- The `contents: write` the pull-request coverage job grants (`on_pr__main.yml:109-112`): forced by the organisation's
  reusable report job, out of this repository's hands.
