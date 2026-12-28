# Modules

## Directory structure

The layer rule is [§ The dependency graph](#the-dependency-graph): the folder under `lib/` **is** the layer, and
`aw_smlq_sfw__check_domain_graph()` fails the configure on any edge outside it.

The per-file tree is generated from the source, not kept here — `make docs` renders it into `build/doxygen/html/`, where
every `.hpp` and `.cpp` under `app/` and `lib/` is an entry and each entry's text is the `/** @file */` block at the top
of the file it describes ([Coding conventions § Comments](CODING_CONVENTIONS.md#comments)): the file's role is written
where the code is, in the commit that changes it.

## The dependency graph

The table mirrors the `DEPS` / `PRIVATE_DEPS` lists of every [CMakeLists.txt](../lib/core/CMakeLists.txt) one to one;
`cmake/aw_smlq_sfw__add_domain.cmake` turns `DEPS` into public links (their headers reach every consumer of the domain)
and `PRIVATE_DEPS` into private ones (the include path stops at the domain's own `src/` and `tests/`).

| Layer | Target | Public `DEPS` | `PRIVATE_DEPS` |
|---|---|---|---|
| `core` | `core` | `aw::aw_tpl`, `nlohmann_json`, `fmt`, `ctre` | — |
| `shared` | `platform` | — | — |
| `shared` | `qr` | `fmt` | — |
| `shared` | `sha256` | — | — |
| `infra` | `telemetry` | `core`, `spdlog`, `fmt`, `prometheus-cpp::pull` | `platform` |
| `infra` | `http` | `core`, `aw::aw_tpl`, `fmt` | `telemetry`, `CURL::libcurl` |
| `infra` | `llm` | `core`, `http`, `platform`, `sha256`, `aw::aw_tpl`, `nlohmann_json`, `fmt` | `telemetry`, `CURL::libcurl` |
| `infra` | `comfy` | `core`, `http`, `aw::aw_tpl` | `telemetry`, `platform`, `nlohmann_json`, `fmt` |
| `infra` | `speech` | `core`, `http`, `sha256`, `aw::aw_tpl` | `telemetry`, `platform`, `Opus::opus`, `Ogg::ogg`, `nlohmann_json`, `fmt` |
| `infra` | `storage` | `core`, `sha256` | `telemetry`, `platform`, `SQLite::SQLite3`, `fmt` |
| `infra` | `web` | `core`, `http`, `aw::aw_tpl` | `telemetry`, `build_info`, `fmt` |
| `infra` | `mcp` | `core`, `platform`, `nlohmann_json`, `fmt` | `telemetry`, `http`, `build_info` |
| `infra` | `character_spec` | `core` | `telemetry`, `fmt` |
| `domains` | `channel_tg` | `core`, `aw::aw_tpl`, `aw::aw_tobus`, `fmt`, `ctre` | `qr`, `telemetry`, `platform`, `Td::TdStatic` |
| `domains` | `brain` | `core`, `aw::aw_tobus`, `aw::aw_tpl`, `fmt` | `telemetry` |
| `domains` | `tools` | `core`, `aw::aw_tpl`, `fmt` | `telemetry`, `nlohmann_json` |
| — | `app` | `core`, `telemetry`, `channel_tg`, `brain`, `http`, `llm`, `fmt`, `aw::aw_tpl`, `aw::aw_tobus` | `platform`, `speech`, `comfy`, `mcp`, `character_spec`, `storage`, `tools`, `web`, `build_info` |

Every row satisfies the layer rule by inspection: a `shared/` module links no `smlq_sfw::` target, an `infra/` one only
`core`/`shared`/`infra`, a `domains/` one only `core`/`shared`/`infra`. The third-party columns are outside the rule, as
before. The `infra/` modules are `telemetry`, `http`, `llm`, `speech`, `comfy`, `storage`, `web`, `mcp` and `character_spec`; the
`shared/` ones are `platform`, `qr` and `sha256`; the `domains/` ones are `channel_tg`, `brain` and `tools`.

A `shared/` module knows no domain's vocabulary — the QR encoder's banner, instructions and output stream belong to the
caller — so a dependency-free capability goes there, never into `core`, which is contracts only.

Module-to-module edges only (infrastructure omitted). The folder under `lib/` is the layer, and the layer is the rule —
a module may link only its own layer or one above it:

```
core     → nothing smlq_sfw::
shared   → nothing smlq_sfw::
infra    → core, shared, infra
domains  → core, shared, infra      never domains: siblings talk through IEventBus on events declared in core
```

The edges as they exist today:

```
app ─────────> channel_tg, brain, tools, telemetry, core, platform, mcp   composition root: may link every domain and every adapter
channel_tg ──> core, telemetry, platform, qr                 telemetry for telemetry/logger.hpp only; qr for the login QR
brain ───────> core, telemetry                               telemetry for telemetry/logger.hpp only
llm ─────────> core, telemetry, http, platform, sha256   the reply client and the image describer; platform owns the provider api_key secret
speech ─────> core, telemetry, http, platform, sha256     the transcriber; the Wyoming synthesizer, its OGG/Opus encoder and its note cache
comfy ──────> core, telemetry, http, platform              the image generator: one ComfyUI job from a template to a picture
character_spec ─> core, telemetry                           the character brief: the specification the build embedded, read into core and scene sections
http ───────> core, telemetry, libcurl                     the blocking POST and GET every adapter runs on, read whole or as it arrives
tools ───────> core, telemetry                               implements core::IToolExecutor: the seven read, note and reaction tools, take_photo, record_audio and the MCP provider's refreshed catalog
storage ─────> core, telemetry, platform, sha256             implements core::IMemoryStore over SQLite
web ─────────> core, telemetry, http, build_info              the web source: one allowlisted HTTPS address to bounded, sanitized documents
mcp ─────────> core, telemetry, http, platform, build_info   the MCP client: JSON-RPC 2.0 over the shared transport or a child process, one request thread per server
telemetry ───> core, platform                                implements core::ITelemetry
platform ────> nothing                                       links no domain and no library
qr ───────────> nothing (fmt only)                             a leaf: any layer may link it, it links none
sha256 ──────> nothing                                       the digest the caches and the import key by
core ─────────> no domain, no aw::tobus
```

## The graph guard

`aw_smlq_sfw__check_domain_graph()`
([cmake/aw_smlq_sfw__check_domain_graph.cmake](../cmake/aw_smlq_sfw__check_domain_graph.cmake), called at the end of the
root `CMakeLists.txt`) reads each module's layer from its directory and fails the configure on any edge outside the rule
— a one-way `domains/brain → domains/channel_tg` or a `shared/qr → core` is caught, not only cycles.

No circular dependencies; `core` defines contracts, the other domains implement or consume them. `telemetry` in
`channel_tg` / `brain` / `tools` is private: only the domains' `.cpp` files include it, so their headers stop at the
domain. The guard also fails on a cycle between domains and on any `smlq_sfw::` link in `core`, because CMake itself
links cyclic static libraries without complaint. The one `smlq_sfw::` target outside `lib/` — `smlq_sfw::build_info`,
the root's generated build-metadata header — is not a registered domain, so the check passes over it as it does over a
third-party target.

## Registering a domain

Every domain registers through `aw_smlq_sfw__add_domain`
([cmake/aw_smlq_sfw__add_domain.cmake](../cmake/aw_smlq_sfw__add_domain.cmake)): `DEPS` are public (their headers reach
every consumer), `PRIVATE_DEPS` are implementation-only — `Td::TdStatic` is one, so no domain other than `channel_tg`
can include TDLib.

`app/tests/tdlib_leak_probe.cpp` is the executable proof: the CTest case `tdlib_headers_are_private_to_channel_tg`
builds it against the `app` and `brain` interfaces and fails the moment TDLib's include path leaks. Domain unit tests
may include their own `src/` and `tests/` headers; that is where test support such as `FakeTdClient` lives, never in
`include/`.

The guard is one of four single-responsibility files the facade
[cmake/aw_smlq_sfw__add_domain.cmake](../cmake/aw_smlq_sfw__add_domain.cmake) includes — warning flags, platform-twin
selection, test registration and the graph guard — so a domain's `CMakeLists.txt` reaches one entry point while each
rule stays reviewable on its own.

## OS primitives

**The trio.** OS primitives are the one thing a domain never implements inline. Each lives in `lib/shared/platform` as a
trio — `include/platform/<name>.hpp`, `src/posix/<name>.cpp`, `src/win32/<name>.cpp` — listed by its `<name>` in
`PLATFORM_SOURCES`, and CMake compiles exactly one twin for the host (`src/win32/` under `WIN32`, `src/posix/`
otherwise) and fails the configure when the twin it picked is missing. No `.cpp` outside `src/posix/` and `src/win32/`
contains a platform `#if`; `app.cpp` installs signal handlers through `ScopedSignalHandlers`.

**No link and no log.** `platform` links nothing (`DEPS` empty) and never logs — `telemetry` itself depends on it — so a
primitive returns what happened and its caller logs it.

**Test support.** A test header that needs the environment or a captured stdout calls `platform::get_env` / `set_env` /
`unset_env` or `platform::CaptureStream`, and `app/tests/test_env.hpp` is a thin Catch2 adapter over them with no
`#ifdef`; a new OS need in a test is a new trio, never a preprocessor branch in the test, and a test that can only exist
on one OS is added to its target under `if(NOT WIN32)` (`platform/tests/posix_test.cpp`,
`platform/tests/child_process_test.cpp`, `platform/tests/file_mode_test.cpp`, `telemetry/tests/metrics_http_test.cpp`,
`telemetry/tests/logger_file_test.cpp`) rather than skipped by `#ifndef _WIN32` or given an unverifiable twin.

**The QR login is in-process.** It is drawn by the `qr` domain (`lib/shared/qr`, byte mode, level M, versions 1-10,
rendered as Unicode half blocks), and `channel_tg` prints it to stderr with its own `[AUTH]` wording, so it needs no
external program on `PATH`; `platform::run_command` stays as the primitive for launching one and is asserted on both
halves.

**The child process.** `platform::ChildProcess` and `platform::spawn_process(argv, env)` are the one way a long-lived
child with pipes is started: `posix_spawnp` resolves the program through `PATH` with the argument vector unchanged,
never a shell; the child's environment is the configured map plus this process's `PATH` and nothing else, and
`posix_spawnp`'s own lookup uses the parent's `PATH`. Its stdin and stdout are pipes, a thread drains and counts its
stderr without keeping a byte, `read` and `write` carry a deadline and `terminate` closes stdin, sends `SIGTERM`, waits
out its grace, then `SIGKILL`s and reaps. The Win32 half is a fail-closed stub (the stdio MCP transport therefore
starts no child there, with a `ponytail:` note in `docs/DEBT.md`), and the spawned children are asserted in
`lib/shared/platform/tests/child_process_test.cpp`, built only where the POSIX half compiles.

**Fail-closed halves.** The Win32 halves are fail-closed stubs wherever they cannot do what the POSIX half does (no
`SA_RESETHAND`, no echo suppression), and where a half is implemented it fails closed rather than reporting success for
work it did not do: `ensure_private_directory` replaces the leaf's DACL with a protected one that grants the owner full
access and nobody else anything, and reports `tightened` when the DACL it found let anyone else in — the same owner-only
outcome as POSIX `0700`.

**The secure CRT.** On MSVC the CRT's "secure" variants are the ones `/W4` accepts (`fopen`, `_wopen`, `getenv` are
C4996): a Win32 twin uses `getenv_s` / `_putenv_s` / `_wsopen_s`, and the Makefile's lint step skips a twin that
includes `<io.h>` / `<share.h>` or calls one of those, since they exist only in the UCRT and a check against glibc would
fail on the declaration, not the code.

**What the lint step covers.** It skips the half the host does not compile, since clang-tidy cannot see a source that is
in no target — but it syntax-checks the other OS's twins that use only standard headers, which is how two compile errors
in the Win32 halves were caught.

## Windows

Windows is a supported, CI-verified target: every workflow builds `msvc-debug` and `msvc-release` on `windows-latest`
and runs the same `make test && make smoke`. The runner image ships no GNU Make, so the build job passes
`windows_setup_cmd: choco install make -y` to the reusable workflow, which runs it on every build (never cache-gated).

The portability rules are [§ OS primitives](#os-primitives): no `#ifdef` in a test, and a one-OS test is added under
`if(NOT WIN32)` rather than given an unverifiable twin. `run_command` exists on both halves (`posix_spawnp` /
`CreateProcessW` with CRT-compatible argument quoting, never a shell) and is asserted on both. The QR login no longer
depends on it: the encoder is in-process and renders identically on Windows, where `qrencode` was the one install the
operator had to make by hand.
