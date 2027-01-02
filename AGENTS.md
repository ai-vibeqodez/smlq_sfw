# AGENTS.md

`smlq_sfw` is a modular C++23 Telegram bot. This file is the router: it lists the document that owns each topic
and the few rules that are always in force, and it points at the agent documents for the rest. Read the routed
document before changing what it describes.

The documentation dependency is one-way: the agent documents below may link to every human page, and a human page
(`README.md`, `SECURITY.md`, a top-level `docs/*.md`) never links to or names an agent document. `make docs-check`
enforces the split.

## Start here

| The change… | Read first |
|---|---|
| touches `lib/` or `app/` | [docs/EVENT_FLOW.md](docs/EVENT_FLOW.md) — the message lifecycle, the lane and the turn producers; [docs/LLM.md](docs/LLM.md) — the model, speech and image clients; [docs/DOMAIN_BOUNDARIES.md](docs/DOMAIN_BOUNDARIES.md) — the seams and the bus; [docs/COMPOSITION.md](docs/COMPOSITION.md) — constructor injection and the composition root; then [docs/CODING_CONVENTIONS.md](docs/CODING_CONVENTIONS.md) |
| changes who may talk to the bot, what is filtered, rate-limited or refused | [docs/DOMAIN_RULES.md](docs/DOMAIN_RULES.md) — binding, by `RULE-*` ID; the change procedure is [DOMAIN_RULE_CHANGE](docs/skills/DOMAIN_RULE_CHANGE.md) |
| changes what the bot does, says or exposes — a reply, a log line, a metric, a database row, an exit code | [docs/E2E_SCENARIOS.md](docs/E2E_SCENARIOS.md) — the executable catalog under `docs/e2e/`; the matching scenario file moves in the same commit as the code |
| touches `CMakeLists.txt`, `cmake/`, `CMakePresets.json`, `conan/`, `Makefile`, `mk/`, `scripts/` | [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) (toolchains, lock, warnings, coverage), [docs/DEPENDENCIES.md](docs/DEPENDENCIES.md) (licences, and what is pinned and what floats); for the Compose targets also [docs/DOCKER.md](docs/DOCKER.md) |
| touches `docker/compose*.yml`, `docker/`, `.github/workflows/` | [docs/DOCKER.md](docs/DOCKER.md) (the graph, scenarios, profiles), [docs/DEPLOYMENT.md](docs/DEPLOYMENT.md) (production, login, proxy, session), [docs/DEPENDENCIES.md § What is pinned](docs/DEPENDENCIES.md#what-is-pinned-and-what-floats) |
| changes how the bot is run locally — the development container, the WireMock double, a host-run bot against a container | [docs/LOCAL.md](docs/LOCAL.md) |
| adds or changes a config key | [docs/CONFIGURATION.md](docs/CONFIGURATION.md) § Adding a setting |
| touches logging, metrics, `/health`, `/metrics`, CLI flags, exit codes | [docs/CODING_CONVENTIONS.md](docs/CODING_CONVENTIONS.md) § Logging / Metrics, [docs/RUNTIME.md](docs/RUNTIME.md) (logs, health, metrics, exit codes) |
| touches the conversation store, the prompt builder or retention | [docs/MEMORY.md](docs/MEMORY.md) |
| touches `lib/shared/platform` or anything that needs a POSIX/Win32 header | [docs/CODING_CONVENTIONS.md § Compiler-specific behaviour](docs/CODING_CONVENTIONS.md#compiler-specific-behaviour), [docs/MODULES.md § OS primitives](docs/MODULES.md#os-primitives) |
| touches `channel_tg` (TDLib) | [docs/DOMAIN_BOUNDARIES.md](docs/DOMAIN_BOUNDARIES.md) and [GUARDRAILS § Non-negotiable rules](docs/ai-agents/GUARDRAILS.md#non-negotiable-rules) |
| concerns a phase, a planned module, or a limit a future phase will impose | that phase's plan `todo/mvp_<phase>.md` — [docs/ROADMAP.md](docs/ROADMAP.md) indexes them |
| is a task, a commit or a pull request | [TASK_LOOP](docs/skills/TASK_LOOP.md), [docs/CONTRIBUTING.md](docs/CONTRIBUTING.md) |
| touches `../tpl`, `../tobus`, `../.github` or `../td` | [GUARDRAILS § Repository access boundaries](docs/ai-agents/GUARDRAILS.md#repository-access-boundaries) |

## Agent documents

**Skills — the step-by-step SOPs:**

- [TASK_LOOP.md](docs/skills/TASK_LOOP.md) — the seven steps from a backlog task to a push, the extra checks a diff calls for, and the failure rules.
- [BUILD_AND_TEST.md](docs/skills/BUILD_AND_TEST.md) — the presets, the gate's commands, the per-OS lint opt-out, sanitizers and fuzz.
- [DOMAIN_RULE_CHANGE.md](docs/skills/DOMAIN_RULE_CHANGE.md) — how a `RULE-*` entry, its generated catalog and its tagged test move together.

**Context, guardrails and contracts:**

- [REPO_CONTEXT.md](docs/ai-agents/REPO_CONTEXT.md) — the tree, the layer table, and where a new file goes.
- [GUARDRAILS.md](docs/ai-agents/GUARDRAILS.md) — the non-negotiable rules, the repository access boundaries, the comment rules and the one-way documentation rule.
- [TEST_CONTRACTS.md](docs/ai-agents/TEST_CONTRACTS.md) — what every test must assert and which check pins it.

## Always in force

- **Read the routed document** before changing what it describes; the table above is the map.
- **Layers, bus, constructor injection** — [GUARDRAILS § Non-negotiable rules](docs/ai-agents/GUARDRAILS.md#non-negotiable-rules).
- **Never log a secret at any level** — [CODING_CONVENTIONS § Logging](docs/CODING_CONVENTIONS.md#logging).
- **A check is never weakened to pass** — fix the cause; if a criterion cannot be met, stop and report.
- **One task = one commit**, and the gate is never narrowed — [TASK_LOOP](docs/skills/TASK_LOOP.md).
- **A `RULE-*` change names the ID** — [DOMAIN_RULE_CHANGE](docs/skills/DOMAIN_RULE_CHANGE.md).
- **A behaviour change moves its E2E scenario** — the matching `docs/e2e/*.md` case, in the same commit — [E2E scenarios](docs/E2E_SCENARIOS.md).
- **`CHANGELOG.md` is generated** — never edit it — [GUARDRAILS § Non-negotiable rules](docs/ai-agents/GUARDRAILS.md#non-negotiable-rules).
- **The documentation is one-way** — a human page never names or links an agent document — [GUARDRAILS § Documentation direction](docs/ai-agents/GUARDRAILS.md#documentation-direction).
- **Keep this file a router.**

## Task loop at a glance

1. Start from a clean tree; the task's Acceptance Criteria are done.
2. Iterate with `make local-quick DOMAIN=<domain> PRESET=<preset>`.
3. Run `make local-gate PRESET=<preset>` before every commit.
4. Run the extra checks the diff calls for — sanitizers, the GCC preset, the scripts' tests, fuzz.
5. Fix the cause; never silence a check.
6. Commit once, with a Conventional Commit message, deleting the task file.
7. Before a push: the GCC test preset and both sanitizers on Linux, and `make test` on Windows for a build change.

A new `.hpp` or `.cpp` under `app/` or `lib/` carries its `/** @file */` block in the same commit: `make file-blocks-check` fails the pull request without it — [CODING_CONVENTIONS § Comments](docs/CODING_CONVENTIONS.md#comments)
An `[auto-e2e]` case lands with its implementation in the same commit: `make e2e-coverage-check` fails the pull request without one — [E2E scenarios](docs/E2E_SCENARIOS.md)
An `[auto-e2e]` case must pass, not only exist: the pull request's `e2e` job runs `make e2e` and fails on a red or unimplemented case — [E2E scenarios](docs/E2E_SCENARIOS.md)

The full text, including the extra-checks table, is [TASK_LOOP](docs/skills/TASK_LOOP.md); the commands are
[BUILD_AND_TEST](docs/skills/BUILD_AND_TEST.md).

## Repository access at a glance

- `../tpl` and `../tobus`: read and modify when the task requires it; commits and pushes need explicit user approval first.
- `../.github`: read freely; modify only when CI needs it, keep a new reusable input backward-compatible, and get approval before a commit or push.
- `../td`: read only — never edit, commit or push.
- The full text: [GUARDRAILS § Repository access boundaries](docs/ai-agents/GUARDRAILS.md#repository-access-boundaries).

## Keeping this file a router

When introducing a new rule, pattern, or library, write the rule into the document that owns the topic — human or
agent — and add here one line that points at it, in the same commit. Do not move a human page's content into the
agent tree or an agent rule into a human page: the dependency is one-way. `make docs-check` fails this file above
its 130-line ceiling.
