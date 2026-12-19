# 174 — compose: the bot image tag is seven releases behind VERSION and `ci-docker-check` cannot see it

**Status: decided, not implemented.**

## Why

The release workflow writes the new number into `VERSION` and pushes the image as `:<version>` and `:latest`, but
nothing in this repository edits `docker/compose.yml`: the comment above the tag makes the bump a manual step of the
release commit, and in seven releases it was never taken. Each release therefore passed its own `make ci-docker-check`
with the Compose graph naming an older image than the one it just published. An operator who follows
`docs/DEPLOYMENT.md` runs `make prod` on a bot seven releases old, against servers, migrations and config keys
documented for 1.7.0 — and the doc sentence that promises the check would have failed the first forgotten bump, if
`check()` implemented that half of the rule.

- `docker/compose.yml:51-52` — `# The release that VERSION names; bump both in the release commit.` /
  `image: ghcr.io/ai-warevo/smlq_sfw:1.0.0`; `VERSION` is `1.7.0` (HEAD `166f248f chore(release): 1.7.0`; tags
  `v1.3.0`…`v1.7.0` exist).
- `docs/DOCKER.md:91` — "the bot image tag follows `VERSION` in the release commit — `make ci-docker-check` fails a
  file that breaks either rule."
- `scripts/compose.py:145-149` — `pinned()` accepts any tag other than `latest` or a digest; `check()` (`:152-226`)
  never reads `VERSION`; the docstring (`:15-19`) ends "A rule the checker cannot see break is a rule that is only
  remembered".
- `mk/ci.mk:47-49` — `ci-docker-check: $(PYTHON) scripts/compose.py check --swap`; run from `on_pr__main.yml:71`
  and `on_wfd__release.yml:68` (the `checks` job, before anything is built or pushed).
- `git log --follow -S'smlq_sfw:1.' -- docker/compose.yml` → one commit, `a0c74328` (`:latest` → `:1.0.0`, while
  `VERSION` was `1.0.0`); none of the eight `chore(release)` commits touches the file.
- No overlay replaces the image (the only `image: ghcr.io/ai-warevo/smlq_sfw` under `docker/` is `compose.yml:52`), so
  `make prod` (`mk/prod.mk:10-16`) starts the 1.0.0 container; `scripts/tests/test_compose.py:29-30` hard-codes the
  same stale tag.

## Acceptance Criteria

1. `scripts/compose.py` `check()` reads `VERSION` once and, in the base render where `base_services` is set
   (`:164-167`), compares the tag of `services[BOT]["image"]` (the text after the last `:` of the name, before any
   `@`) with it; a mismatch appends `f"{label}: {BOT} image {image!r} does not follow VERSION {version}"`. `pinned()`
   is unchanged and the module docstring (`:15-18`) states the rule.
2. `scripts/tests/test_compose.py`: `PINNED[BOT]` (`:30`) is built from the real `VERSION`; `CheckTests` gains
   `test_the_bot_image_tag_that_lags_version_fails` (a patched `render` answering `:0.0.1` → `check() == 1`, stderr
   naming the image and `VERSION`); `ScenarioFileTests` (`:404-415`) gains a case asserting
   `f"ghcr.io/ai-warevo/smlq_sfw:{VERSION}"` is in `docker/compose.yml` — it runs under `make lint` with no Docker.
3. `docker/compose.yml:52` becomes `ghcr.io/ai-warevo/smlq_sfw:1.7.0` in the same commit, and the `:51` comment names
   the check.
4. On today's tree `make ci-docker-check` exits 1 with `scenario=base brain=none embed=none: smlq_sfw image
   'ghcr.io/ai-warevo/smlq_sfw:1.0.0' does not follow VERSION 1.7.0`; after the bump it prints
   `COMPOSE OK (16 combinations)` and exits 0.
5. `python3 -m unittest scripts/tests/test_compose.py` passes; the new `CheckTests` case fails when the comparison is
   removed from `check()`, and the new `ScenarioFileTests` case fails when `docker/compose.yml` is reverted to `1.0.0`.
6. A release pull request that bumps `VERSION` without the Compose tag fails `on_wfd__release.yml`'s `checks` job
   (`:68`) before the build job starts; one that bumps both passes.
7. `docs/DOCKER.md:91` stays exactly as written — it becomes true — and `make prod` pulls the image `VERSION` names.
8. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make ci-docker-check` (the one target whose code
   path changes) passes with the unit tests under `scripts/tests/`. The fix carries the tag bump in the same commit,
   or its own gate and compose job fail — the proof that the check works.
9. One commit: ``fix(compose): the bot image tag is seven releases behind VERSION and `ci-docker-check` cannot see
   it``, deleting this task file.

## Files

1. `docker/compose.yml` — the tag and its comment.
2. `scripts/compose.py` — `check()` and the docstring; `scripts/tests/test_compose.py` — the fixture and two cases.
3. `docs/DOCKER.md` — no edit; the sentence that must stay truthful.

## Dependencies

- 158 (docker: stop grace period) also edits `docker/compose.yml`: independent, but one rebases on the other.
- The release workflow's reusables under `ai-warevo/.github` are unverifiable here; this repository's release workflow
  has no step that edits `docker/compose.yml`, and the history shows no bump in seven releases, so the conclusion
  holds either way.
- From this task on, every release commit touches `docker/compose.yml`. Issues #8/#10 (the PostgreSQL cutover, task
  154) are unrelated.

## Out of scope

- Automating the bump in `on_wfd__release.yml`: a `.github/` change needing approval — the manual step the `:51`
  comment names stays, now enforced where it is read.
- A local override of `services.smlq_sfw.image` (`docs/DOCKER.md:91`): `check()` renders only its explicit `-f`
  files, so an override does not trip the rule.
- Whether `reusable__release__publish.yml` edits the file: unverifiable, and moot given the history.
- The other images' pins: `pinned()` and the digest checks are unchanged.
