# 172 — ci: bake `libclang-rt-22-dev` into the CI image and dedupe the fuzz job

**Status: decided, not implemented.**

## Why

The fuzz smoke job exists twice, byte for byte, in two workflows, and each copy downloads one apt package on every
pull request and every push to `main` — a network round-trip to the Ubuntu mirrors that can stall or fail the check
for a reason that is not the change. The image the job runs in could carry the package: the development image already
does, and the rule for the dev image is that a tool the Makefile names is added in the same change. Two copies of one
job also drift together or not at all — a change to `FUZZ_TIME`, the image tag or the checkout SHA must be made twice,
and nothing checks it.

- `.github/workflows/on_pr__main.yml:91-103` and `.github/workflows/on_push__main_build.yml:65-77` — the `fuzz` job
  is identical in both files: same `container`, `timeout-minutes: 25`, checkout SHA, the `apt-get update && apt-get
  install -y --no-install-recommends libclang-rt-22-dev` step, and `make fuzz FUZZ_RUNS=2000 FUZZ_TIME=10`.
- `docker/Dockerfile.ci.clang-22-libstdcxx:1-28` never installs `libclang-rt-22-dev`; `docker/Dockerfile:40` (the
  development image) does.
- `on_pr__main.yml:98-99` — the comment that justifies the apt step; `docs/FUZZING.md:99-102` documents it as the
  design.
- `docs/DEVELOPMENT.md:16-17` — "it carries every tool the Makefile names … so a tool the Makefile gains is added
  there in the same change"; `:96-97` — a CI job "never rebuilds a dependency from source over the network".
- `on_push__main_docker.yml:8-23` rebuilds the three variants on a `docker/**` change; `:109-125` is the `verify`
  step that already names a missing Conan package an image defect.

## Acceptance Criteria

1. `docker/Dockerfile.ci.clang-22-libstdcxx` gains, after `FROM ${BASE_IMAGE}`, one layer:
   `RUN apt-get update && apt-get install -y --no-install-recommends libclang-rt-22-dev && rm -rf /var/lib/apt/lists/*`.
2. The `verify` step of `on_push__main_docker.yml` (`:109-125`) checks that the `clang-22-libstdcxx` image carries the
   libFuzzer runtime (`dpkg -s libclang-rt-22-dev`, or `test -e` of the runtime archive), so its absence is an image
   defect the workflow names. The change under `.github/` needs maintainer approval before commit or push.
3. The "libFuzzer runtime" step is deleted from both fuzz jobs (`on_pr__main.yml:98-101`,
   `on_push__main_build.yml:72-75`), their comments say the image carries the runtime, and `docs/FUZZING.md` § CI says
   so.
4. After the image is rebuilt and pushed, the `fuzz` job on a pull request runs no `apt-get` and its log shows no
   `Get:` / `Fetched` lines; `make fuzz FUZZ_RUNS=2000 FUZZ_TIME=10` still runs every target and passes.
5. `verify` fails when the image lacks the runtime — proved locally by removing the `RUN` line and reading the verify
   step's exit.
6. The two fuzz jobs are identical after the edit, or one composite call (`.github/actions/fuzz-smoke/action.yml` in
   this repository, or a reusable in `ai-warevo/.github`); if the collapse is deferred, the identical seven-line jobs
   stay, and no reusable input is added or changed.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. Two commits, because the image must be on GHCR before the apt step goes: first ``ci: bake `libclang-rt-22-dev`
   into the CI image and dedupe the fuzz job`` with the Dockerfile, the `verify` step and `docs/FUZZING.md`; once
   `on_push__main_docker` has pushed the `clang-22-libstdcxx` variant, `ci: drop the fuzz job's libclang-rt apt step`
   with both workflows and the collapse if taken, the second deleting this task file.

## Files

1. `docker/Dockerfile.ci.clang-22-libstdcxx` — the runtime layer.
2. `.github/workflows/on_push__main_docker.yml` — the `verify` step.
3. `.github/workflows/on_pr__main.yml`, `.github/workflows/on_push__main_build.yml` — the fuzz jobs; optionally
   `.github/actions/fuzz-smoke/action.yml`.
4. `docs/FUZZING.md` — § CI.

## Dependencies

- 169 adds fuzz targets this job runs: independent — this task changes the job's setup, not its targets; one rebases
  on the other.
- The `on_push__main_docker` rebuild that the first commit triggers must have pushed the variant before the second
  commit lands, or the fuzz job fails for a day.
- The organisation reusable's `apt_packages` for the sanitizer job (`on_pr__main.yml:80`) is out of this repository's
  hands and is not touched.

## Out of scope

- The sanitizer job's apt list — the organisation's reusable workflow.
- The CI image's floating `BASE_IMAGE` tag: an owner decision recorded in `docs/DEPENDENCIES.md` § What is pinned.
- A ccache for the fuzz tree: not evidenced as a problem, not measured.
- The release workflow's two `ubuntu-latest` runners (`on_wfd__release.yml:84`, `:128`) — too small to stand alone.
