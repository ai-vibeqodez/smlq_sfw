# Development

## Toolchains and presets

Every `make` command takes `PRESET=<preset>`. Use `clang-22-libcxx-debug` on Linux for the linting toolchain,
`gcc-15-debug` for the GCC build, and `msvc-debug` or `msvc-release` on Windows. The default follows the host, but
explicit presets are safer in saved commands.

The presets are in `CMakePresets.json`. Conan generates each preset's toolchain under `build/<preset>/` and does not
write a root `CMakeUserPresets.json`.

A Linux host needs CMake 4.3 or newer, clang 22, libc++/libc++abi 22, clang-format-22, clang-tidy-22, lld-22, clang's
libFuzzer runtime (`libclang-rt-22-dev`) for `make fuzz`, GCC 15 and gcovr for GCC sanitizer/coverage presets, doxygen
1.18 for `make docs` (Ubuntu 26.04 packages 1.15, so this is the release tarball), and `gperf` for TDLib's configure.
`docker/Dockerfile` provides the development image and builds TDLib for both toolchains; it carries every tool the
Makefile names — both toolchains, `gperf`, `gcovr`, `doxygen` 1.18 from its release tarball, CMake ≥ 4.3, Conan 2.35.0
and Python 3 for the `scripts/` helpers — so a tool the Makefile gains is added there in the same change. Both it and
`docker/Dockerfile.prod` (the release image) pin `ubuntu:26.04` by index digest, and so does each Dockerfile's
`# syntax` line (the same frontend digest in all five; the bump commands sit above the pinned lines). CI's build, test,
lint and sanitizer jobs run in `ghcr.io/ai-warevo/smlq_sfw/ci-cpp23:<variant>`, rebuilt by `on_push__main_docker` from
the organisation's image — a pull request, `main` and a release all pass the same `docker_image_prefix`, because the
reusable's default image carries neither the lint tools nor the first-party Conan packages. The CI jobs outside the
image are those of `on_push__main_coverage_n_pages` and `on_pr_push__main_docs`: they need only `git`, `make`, Python 3
and Doxygen. Third-party actions are pinned by commit SHA with the release they name in a comment; the reusable
workflows and the CI image tags float on `main` by owner decision
([DEPENDENCIES § What is pinned](DEPENDENCIES.md#what-is-pinned-and-what-floats)) — an audit that flags `@main` on a
first-party
reusable has found that recorded exception, not a gap.

## Toolchains

| Host | `PRESET` | Compiler | Build | Test | Lint |
|---|---|---|---|---|---|
| Linux | `clang-22-libcxx-debug` | clang 22, libc++ | ✓ | ✓ | ✓ (`make lint`, `clang-22-libcxx-lint`) |
| Linux | `gcc-15-debug` | GCC 15 | ✓ | ✓ | — |
| Linux | `gcc-15-asan` / `gcc-15-tsan` | GCC 15 + sanitizer | ✓ | ✓ | — |
| Linux | `clang-22-libstdcxx-fuzz` | Clang 22 + libFuzzer/ASan/UBSan | fuzz targets only | — | — |
| Windows | `msvc-debug` / `msvc-release` | MSVC 19.5 (`cl`), VS 18 generator | ✓ | ✓ | — |

Lint (`clang-format-22`, `clang-tidy-22`) runs on the Linux clang-22 toolchain only; CI's lint job is Linux-only and the
Windows job runs build and test. A missing tool fails `make lint`; a skip that reads as success is how an unlinted
change reaches CI. `LINT_SKIP=1` (`make local-gate PRESET=msvc-debug LINT_SKIP=1`) is the explicit opt-out for a Windows
host — a change made there is linted for the first time in CI, and a lint failure there is a Windows-side gap, not a
flaky check. Format the code (`make format`, if `clang-format-22` is installed) or run the gate on Linux before pushing.
Sanitizers run on every pull request and on every push to `main`
([§ Warnings and sanitizers](#warnings-and-sanitizers)): both workflows call the shared
`reusable__common__sanitizers_cpp23` with the same inputs as the release, so a PR exercises exactly what a release
would, and a memory or threading defect fails the PR that introduces it.

## Build loop

The commands, in order, with what each needs: [LOCAL § From source, on the host](LOCAL.md#from-source-on-the-host).

`make build` and `make test` do not re-package dependencies. `make deps` writes `build/<preset>/.deps.stamp` and reruns
when `conan/conanfile.py`, `conan/conan.lock`, or the preset profile changes. Re-run it after `make local-update-deps`,
changing `../tpl` or `../tobus`, or `make local-clean`.

`make docs` takes no `PRESET`: it renders the per-file `/** @file */` blocks and the `docs/*.md` pages with Doxygen into
`build/doxygen/html/index.html`, and fails on a source file without a block and on any Doxygen warning. It also lists
the non-Markdown files the docs link to (`cmake/`, `LICENSE`, `app/config.base.json` and the `app/config.*.json.example`
templates), which carry no brief by design. `on_push__main_coverage_n_pages` publishes it on every push to `main`: the
reference at https://ai-warevo.github.io/smlq_sfw/docs/, the coverage report at
https://ai-warevo.github.io/smlq_sfw/coverage/, and a two-link index at the site root, each folder wiped before its
copy. The `gh-pages` branch is deploy-owned, never edited by hand. The guard itself is `make file-blocks-check`, a
prerequisite of `make docs`: CI runs it on every pull request in `on_pr_push__main_docs`, while Doxygen itself runs
only on `main`, so a file without its block fails the pull request that adds it.

`make smoke` starts the installed binary with `--version` and needs no credentials; that is the whole of the automated
smoke path. A run against a real TDLib, ComfyUI or LLM service is a separately labelled, secret-bearing job, never part
of the gate; the `integration` profile's `http-mock` gives that run a deterministic LLM without a model
([LOCAL](LOCAL.md#test-double-for-http-services)).

Two layers start the real executable. The CTest case `smlq_sfw_version_smoke` runs the built binary with `--version` in
every preset; `make smoke` (CI's `test_cmd` after `make test`) runs the *installed* `dist/<preset>/bin/smlq_sfw`, so a
library missing from the installed tree or the runtime image fails CI instead of the production container.

The multi-step targets (`deps`, `lint`, `local-lock`, `ci-lock-check`, `tdlib-pin`, `rules-check`, `debt-check`,
`docs-check`, `lines-check`, `file-blocks-check`, `e2e-coverage-check`, `coverage`, `smoke`, and the Compose targets
`local`, `local-docker`, `local-mock`, `local-docker-mock`, `prod` and `ci-docker-check`) use Python 3 standard-library
helpers under `scripts/`. They use `python3` on Linux and `python` on Windows; set `PYTHON=<executable>` to override
it. Every helper's exit paths are pinned by a test under `scripts/tests/`, which `make lint` runs.

Targets are grouped by ownership: build/test and dependency targets — `format` included — are shared by CI and local
use; `ci-*` checks are pipeline-only and read-only; the `local`/`local-docker`/`local-mock`/`local-docker-mock` targets
are the four ways to run it on a developer's box, each starting the graph and then the bot, and the other `local-*`
targets are the developer loop and the stack's helpers; `prod` is the one production entry point and `prod-*` its
helpers. `make help` lists them by zone. Compose inputs use the `COMPOSE_*` namespace: `COMPOSE_LLM_BRAIN`,
`COMPOSE_LLM_EMBED`, `COMPOSE_LLM_OBS`, `COMPOSE_SERVICE`, `COMPOSE_PROJECT`, `COMPOSE_MODELS_SRC`; the scenarios and
their files are in [DOCKER](DOCKER.md#compose-services).

The Makefile is split along the same zones: the root keeps what every target reads — `PRESET`, `PYTHON`, `BUILD_TYPE`,
the two stamps, `SMLQ_BIN`, the `COMPOSE_*` inputs — and `help`, then includes `mk/build.mk`, `mk/quality.mk`,
`mk/local.mk`, `mk/prod.mk` and `mk/ci.mk`, each owning its targets and their `.PHONY` line (the local Compose targets
sit with the developer loop in `local.mk`, the production ones in `prod.mk`). A new target goes into the module of its
zone, with its typical invocations in a comment above it (`# make local COMPOSE_LLM_BRAIN=gpu`). The CI and development
images copy `Makefile` and `mk/` together, because they run `make ext-deps` at build time; the CI images also run
`make deps`, baking the whole Conan closure — `libcurl`'s autotools toolchain included — so a CI job installs from the
local cache and never rebuilds a dependency from source over the network. The image build is the one place a source
download happens: it runs on a `conan/` change, and a push that changes `conan/` still runs its build jobs against the
previous image. A file the recipes discover never becomes a make word: `find -print0` writes the list and `xargs -0`, or
a NUL-separated `--*-from` file that `scripts/lint.py` reads, turns it back into arguments — a path in a branch cannot
reach the shell as code.

For the inner loop, build and run one domain's tests:

```bash
make local-quick DOMAIN=brain PRESET=<preset>
```

Before a code commit, run the complete gate:

```bash
make local-gate PRESET=<preset>
```

The debug journal and the AI suite are on-demand commands, never part of the gate: `make traces` and
`make trace TRACE=<id>` print the recent turns and one turn's steps from the run's database
([Runtime § Turn traces](RUNTIME.md#turn-traces)),
and `make eval` runs the AI regression suite through the headless turn pipeline against the live local server
(`--mode model` keeps the direct prompt regression; [AI evals](EVALS.md)). `make e2e`
runs the end-to-end scenario catalog ([E2E scenarios](E2E_SCENARIOS.md)); it builds the e2e targets, is strict about an
unimplemented `[auto-e2e]` case and is never part of the gate; CI runs it on every pull request and every push to `main`
as its own job. `make e2e-coverage-check` is its text-only floor, which CI runs on every pull request too. `make fuzz`
builds the gated libFuzzer tree and runs every target against its seed corpus for a bounded number of runs and seconds
([Fuzzing](FUZZING.md)); it is Linux-only and never part of the gate.

Test cases of one binary share fixed temp directories, so each test executable gets its own `RESOURCE_LOCK` and runs
serially while different binaries run side by side (`ctest --parallel`). `make lint` builds its own tree,
`build/clang-22-libcxx-lint`, with clang-tidy on every translation unit.

The gate formats, runs `lines-check` (every C++ file under `app/` and `lib/` — a source, a header, a template/inline
unit or a module unit, whatever its extension — is at or below 500 lines, blank lines and comments counted), builds,
tests, lints, and runs `rules-check` (the domain rule catalog must match the rows that generate it and cite only test
cases that exist), `debt-check` (every `ponytail:` marker under `app/` and `lib/` is in [DEBT.md](DEBT.md), which is
generated from them) and `docs-check` (every `docs/*.md` page is linked from `README.md`, every `docs/e2e/*.md`
scenario page is linked from `docs/E2E_SCENARIOS.md`, stays under its 200-line ceiling and states each case with its
tag class, setup, action and at least one machine-checkable assertion surface, every `local-*`/`prod-*`/`ci-*` target is
named in a page, every relative link and `#anchor` resolves, and a human page that names or points into the instruction
tree fails). CI runs `docs-check`, `lines-check`, `rules-check`, `debt-check`, `file-blocks-check` and
`e2e-coverage-check` as their own jobs in `on_pr_push__main_docs` on every pull request and every push to `main`: text
only, so a documentation-only pull request costs a checkout and a script, and a stale `DOMAIN_RULES.md` or `DEBT.md`
fails the pull request that made it instead of the next contributor's gate. Lint runs on the clang-22 toolchain; CI
lints on Linux and builds/tests on Windows. On Windows, `LINT_SKIP=1` is an explicit local opt-out, and CI performs
the first lint there.

## Conan and lockfiles

Every dependency, `tpl` and `tobus` included, is a Conan requirement turned into an imported target — never
`add_subdirectory` or FetchContent.

Conan builds a package its cache lacks from source, and that third-party compiler warns about code this repository does
not own; `scripts/deps.py` holds every Conan command's output back and prints it only when the command fails, so
`make deps` and `make lint` show this project's own warnings — and a dependency build that fails still dumps its whole
log.

After changing `conan/conanfile.py`, regenerate and commit the lockfile:

```bash
make local-lock PRESET=gcc-15-debug
```

`make local-lock` is the one explicit refresh: it resolves the graph unlocked with Conan `--update`, so ranges pick up
what ConanCenter has today. The lock's `build_requires` (`libtool`, `autoconf`, `pkgconf`, `meson`, `ninja`, …) are
libcurl's autotools build toolchain, not this project's — ConanCenter's recipe offers no CMake switch, and they never
link into the binary ([DEPENDENCIES § What is pinned](DEPENDENCIES.md#what-is-pinned-and-what-floats)). CI runs
`make ci-lock-check` on
every pull request and push instead, and that never updates: it resolves against the committed lock (`--lockfile`,
`--lockfile-partial`, `--lockfile-clean`) and compares the name/version closure, so a newer ConanCenter release
(`openssl/3.6.5` against a locked `3.3.2`) cannot fail a PR that changed nothing — only a `conanfile.py` that disagrees
with the lock does. The lock includes ConanCenter recipes and transitive packages. `aw_tpl`, `aw_tobus`, and the pinned
TDLib recipe remain outside the lock by design; `make install` records the packaged sibling commits. One blind spot by
construction: a direct requirement added or removed while another package still provides it (`civetweb` through
`prometheus-cpp`) leaves the closure unchanged and is not reported — the lock would not change either. The clock is
`.github/workflows/on_schedule__lock_refresh.yml`: every Monday at 06:00 UTC it resolves ConanCenter again in the
project's CI image and, when the closure moved, builds and tests the suite on the refreshed lock before opening one pull
request — so a bump arrives already built and tested against the new lock, and `make local-lock` remains the way to take
a release early.

## Warnings and sanitizers

Every first-party target — each domain and its tests through `aw_smlq_sfw__add_domain`, the app targets by hand — gets
`aw_smlq_sfw__warn()` in `cmake/aw_smlq_sfw__add_domain.cmake`:
`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion` on GCC/Clang, `/W4 /permissive-` on MSVC. They are
**errors by default**: `SMLQ_WARNINGS_AS_ERRORS` defaults to `ON`, so a local build refuses a warning exactly as CI does
and a clean tree here is a clean CI job; `-DSMLQ_WARNINGS_AS_ERRORS=OFF` is the local opt-out for a half-finished edit —
a build directory keeps the value it was configured with, so passing the flag again is how it changes — and a commit
never carries a warning. Fix a warning at its cause — rename the shadowing local, cast the signed flag constant
explicitly, delete the dead function — never with a `#pragma` or a `-Wno-`. GCC's `-Wshadow` is stricter than clang's:
it flags a constructor parameter or a lambda local that hides a field or an enclosing local, so a clean clang tree can
still fail the `gcc-15` CI job; `make test PRESET=gcc-15-debug` is in the task loop for build changes for that reason.
Third-party headers never warn under `-Werror`: every dependency is an imported target, and CMake treats an imported
target's include directories as `SYSTEM` by default (the `SYSTEM` property is true for imported targets), which is
`-isystem` on GCC/Clang — so nothing marks them `SYSTEM` by hand, and a `NO_SYSTEM_FROM_IMPORTED` on a consumer would
undo it.

Linux-only sanitizer and coverage targets use GCC presets:

```bash
make asan
make tsan
make coverage
```

A sanitizer failure blocks the change that introduced it. TSan failures caused by the container refusing to disable ASLR
are infrastructure failures, not passes.

The sanitizer presets instrument the first-party libraries too. `gcc-15-tsan` and `gcc-15-asan` map to their own Conan
profiles (`conan/profiles/gcc-15-tsan`, `gcc-15-asan`), which include the base `gcc-15` profile and set
`aw_tpl/*:sanitizer` and `aw_tobus/*:sanitizer`; the recipes turn that option into `-fsanitize=thread` or
`-fsanitize=address,undefined` on their own build, and because an option is part of the package id, the instrumented
binaries are distinct packages that never shadow the plain ones. Without this, TSan cannot see the release store that
publishes a `Task`'s result or the bus dispatcher's in-flight count — both live in the library — and reports every
cross-thread reader as a data race while verifying nothing inside the scheduler. Three residual blind spots remain, and
all come from linking uninstrumented code: (1) a third-party singleton's first use is invisible to TSan, so a race
report naming one is not a defect — the cap test in `lib/infra/llm/tests/llm_test.cpp` logs once on `main` for that
reason, as `runtime.cpp` does before any pool work; (2) at `-O0` every `inline` function is emitted out-of-line as a
COMDAT, and the linker keeps whichever copy it sees first — an uninstrumented library's copy of
`std::atomic<bool>::load(memory_order)` silently turned every acquire load in the program into a plain load, which is
why the sanitizer presets compile at `-O1`: inlined into instrumented callers, the primitive is seen; (3)
`std::exception_ptr`'s refcount lives in libstdc++ too, so rethrowing a stored exception — or reading its `what()` — on
a thread other than the one that produced it, after that thread released its last copy, is reported against the
exception object; copy the message where the exception arrived, which is what `wiring::describe()` does in the app and
what the stopped-worker case in `lib/infra/llm/tests/llm_test.cpp` now does in its completion handler. One path is still
unverifiable on GCC: `Task::result()` from a non-pool thread blocks on libstdc++'s futex-based `std::binary_semaphore`,
whose wake goes through the raw `syscall()` entry that TSan does not model, so a test that reads a Task's value across
that wait races only in TSan's view. The tests join such tasks without reading the value.

SQLite is a blind spot of its own, and the one the TSan preset suppresses. Every store the graph opens on `storage.path`
is a separate connection on one WAL database, and SQLite serialises those connections with POSIX file locks on the
`-shm` file while reading and writing the wal-index header without a lock — a double read validated by a checksum, which
`wal.c` marks `SQLITE_NO_TSAN` for Clang builds and names a ThreadSanitizer false positive (`tag-20200519-1`). GCC gets
no marker, and the accesses reach TSan through its `memcpy`/`memcmp` interceptors, so when a reader's header read lands
inside a writer's transaction the reader's `walIndexTryHdr` or `walTryBeginRead` is reported against the writer's
`walIndexWriteHdr` — by timing, which is why one CI run fails and the next passes. The `gcc-15-tsan` test preset hands
libtsan `cmake/gcc-15-tsan.supp`, which names exactly those three functions: a race anywhere else in `sqlite3.c` —
a misuse of the API on this side — still fails the run, and a report naming a fourth function of the protocol extends
the file with its evidence. The file is loaded through the preset only, so a TSan run goes through `ctest --preset
gcc-15-tsan` (what `make tsan` and `make test` do), never a bare test binary; a path that does not resolve stops libtsan
before the first test.

The ASan preset disables UBSan's `vptr` check (`-fno-sanitize=vptr`) for a build reason, not a runtime one: the check
makes the compiler emit a `typeinfo` reference for every type that is downcast — every
`static_cast<td_api::…&>(*object)` in `channel_tg` — and TDLib is a prebuilt Conan package compiled without RTTI, whose
archives carry the vtables but no `typeinfo` symbols, so those references do not link. Removing the flag fails the link
of `smlq_sfw` on `typeinfo for td::td_api::message` and the other downcast types.

## Coverage

**Coverage is measured, then gated five points under.** `make coverage` builds `gcc-15-coverage`, runs the suite
serially and reports the line coverage of `app/` and `lib/` (tests and `main.cpp` excluded) with gcovr — 88 % once the
tests that asserted nothing were gone — and `min_coverage` in both workflows (83) stays within five points of that
measurement, so a real drop fails CI instead of going unnoticed under a stale floor. Raise the gate with the number;
never lower it to pass. The percentage means something only because every test case asserts something production code
did ([Coding conventions § Testing](CODING_CONVENTIONS.md#testing)): a case that is `SUCCEED()` alone, or a copy of
production logic the test file defines and then checks against literals, covers nothing, so it is deleted rather than
counted — and a module with no behaviour is not in the tree ([ROADMAP.md](ROADMAP.md)).

`gcovr` runs with `--merge-mode-functions=merge-use-line-min`: an inline header constructor emitted into several
translation units can be attributed to different header lines (gcovr 8.8's strict default refuses that), and the
documented merge keeps the function at its first line without excluding it or lowering line coverage.

## Architecture rules

Read [`DOMAIN_BOUNDARIES.md`](DOMAIN_BOUNDARIES.md) and [`COMPOSITION.md`](COMPOSITION.md) before changing `lib/`.
Events cross domain boundaries through `aw::tobus::IEventBus`; domains do not call one another directly. Dependencies
are injected from `app/`, and platform-specific code stays in `lib/shared/platform`.

The business rules — who may talk to the bot, what is filtered, rate-limited or refused — are cataloged by stable
`RULE-*` ID in [`DOMAIN_RULES.md`](DOMAIN_RULES.md): a rule changes only in a task that names its ID and updates the
entry and its tagged test in the same commit, a new rule arrives the same way, and every implemented entry is pinned by
a Catch2 case tagged with that ID.

The 500-line ceiling on every `.cpp`, its exceptions and the test rules are in
[CODING_CONVENTIONS § Testing](CODING_CONVENTIONS.md#testing).

Use [`CONTRIBUTING.md`](CONTRIBUTING.md) for branch, commit, and pull request rules. Use
[`DEPENDENCIES.md`](DEPENDENCIES.md) when adding a library or changing its version/license.
