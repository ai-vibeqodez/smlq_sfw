# Repository context

`smlq_sfw` is a modular C++23 Telegram bot. This page is the agent's map of the tree; the human-facing
description is [MODULES](../MODULES.md), and the per-file tree is generated from the source, not kept
here — `make docs` renders it into `build/doxygen/html/`, where every `.hpp` and `.cpp` under `app/` and `lib/`
is an entry and each entry's text is the `/** @file */` block at the top of the file it describes
([MODULES § Directory structure](../MODULES.md#directory-structure),
[CODING_CONVENTIONS § Comments](../CODING_CONVENTIONS.md#comments)).

## Repository layout

```
app/              executable: app.cpp = CLI bootstrap (run(argv)); runtime.cpp = the composition root
                  (run_configured, host-agnostic: a TUI/GUI/library host calls it with its own StopSource)
lib/core/         contracts: interfaces, events, types, error codes, config. Links nothing smlq_sfw::.
lib/shared/       leaf utilities, link nothing smlq_sfw::: platform (OS primitives, one trio per feature,
                  include/platform/<name>.hpp + src/{posix,win32}/<name>.cpp), qr (QR Code encoder), sha256 (the FIPS digest the
                  caches and the history import key by)
lib/infra/        implementations behind a core interface, never on the bus: telemetry (logging, metrics,
                  health), llm (the llama.cpp HTTP adapter), speech, comfy (the ComfyUI job client), storage (the one SQLite
                   conversation store), web (the allowlisted fetcher behind core::web::IWebContentSource),
                   mcp (the MCP client behind core::IMcpClient), character_spec (the character brief, embedded at build
                   time). A module
                  arrives with the phase that first calls it, never ahead of it as a stub
lib/domains/      isolated from one another, each reached only through core contracts: channel_tg (TDLib ↔ IChannel),
                  brain (business logic orchestrator), tools (the tool registry, validation and execution behind
                  core::IToolExecutor)
docs/             architecture, conventions, rules — what is built and binding; ROADMAP.md indexes the phase plans
todo/             what is next: backlog tasks `NNN-*.md` (one commit each) and phase plans `mvp_<phase>.md`
scripts/          Python 3 standard-library helpers for the Makefile's multi-step targets (deps, lint, lock, coverage, smoke,
                  compose, rules, debt — the generators and checkers behind docs/DOMAIN_RULES.md and docs/DEBT.md)
mk/               the Makefile's modules, one per zone: build.mk, quality.mk, local.mk (the developer loop and the
                  local Compose targets), prod.mk, ci.mk — the root Makefile keeps the shared variables and help
                  and includes them (DEVELOPMENT § Build loop)
docker/           the Compose graph: compose.yml (the base), the scenario overlays (local, local-wiremock, prod),
                  profiles/ (the depends_on fragments), the dev and CI Dockerfiles (DOCKER § Compose services)
tools/            outside the build, but for ComfyUI/character_spec.md, which CMake embeds into infra/character_spec:
                  the agent and ComfyUI specs, wiremock/ (mappings + __files for the http-mock test double, LOCAL
                  § Test double for HTTP services) and evals/ (the AI eval datasets, EVALS)
```

## Layers

The folder under `lib/` **is** the layer, and the layer **is** the dependency rule:

| Layer | Module | May link (`smlq_sfw::`) |
|---|---|---|
| `core` | `core` | nothing |
| `shared` | `platform`, `qr` | nothing |
| `infra` | `telemetry` | `core`, `shared`, `infra` |
| `domains` | `channel_tg`, `brain`, `tools` | `core`, `shared`, `infra` — **never another `domains/` module** |

The human-facing statement of the same rule is [Modules § The dependency graph](../MODULES.md#the-dependency-graph).

## Where new code goes

A contract another module implements → `core/`; a dependency-free capability → `shared/`; an implementation of a
`core` interface → `infra/`; anything that publishes or subscribes on `IEventBus` → `domains/`.
`aw_smlq_sfw__check_domain_graph()` (root `CMakeLists.txt`) fails the configure on any edge outside this table, so
the rule is enforced, not remembered. Each file's role is its own `/** @file */` block; `make docs` renders the
tree into `build/doxygen/html/` ([CODING_CONVENTIONS § Comments](../CODING_CONVENTIONS.md#comments)).
