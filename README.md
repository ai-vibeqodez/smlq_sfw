# ❤️ aw::smlq_sfw

> **Virtual Wife** — Samantha Lambarquni, an AI character living in a C++23 Telegram bot: it logs in like a person, answers only the people it should, and replies from a local model. Trigger word: `smlq_sfw`.

[![C++23](https://img.shields.io/badge/C++-%2300599C.svg?logo=c%2B%2B&logoColor=white)](https://cppreference.com)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Coverage](https://raw.githubusercontent.com/ai-warevo/smlq_sfw/refs/heads/badges/coverage.svg)](https://ai-warevo.github.io/smlq_sfw/coverage/)
<br />
[![PR Build](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_pr__main.yml/badge.svg)](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_pr__main.yml)
[![Release](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_wfd__release.yml/badge.svg)](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_wfd__release.yml)

## What it does

**Built.**

- **Telegram login** — QR, a phone code or a 2FA password, in the terminal; the session is cached on disk, so it happens once ([Deployment](docs/DEPLOYMENT.md#first-time-login)).
- **Answers only who it should** — default deny: the husband plus the contacts Telegram names, and nothing else; every rule is a `RULE-*` ID in [Domain rules](docs/DOMAIN_RULES.md).
- **Replies from a local model** — llama.cpp over the OpenAI-compatible API, typing simulation and a natural pause first, and a fixed fallback when a generation fails, so a question is never left unanswered ([Event flow](docs/EVENT_FLOW.md)).
- **Remembers the conversation** — every accepted message and delivered reply is in one SQLite file; the reply is built from the newest 24 messages inside the 8,192-token budget, and a burst of messages gets one answer ([Memory](docs/MEMORY.md)).
- **Recalls older conversations** — each message is embedded by a second local model, and the replies' prompt gains up to 8 similar older messages of that chat inside a 2,200-token section; a failed embedding or search only costs the recall, never the reply ([Memory § Recall](docs/MEMORY.md#recall)).
- **Observable** — `/health`, `/ready` and `/metrics` on one local port, ready for Prometheus ([Runtime](docs/RUNTIME.md#health-endpoint)).
- **One binary, one config** — flags, a base file and its per-mode override, nothing ambient; the release image runs it read-only with the state on a volume ([Deployment](docs/DEPLOYMENT.md#ways-to-run), [Docker Compose](docs/DOCKER.md#development-and-production-compose)).

**Next.** One release per phase and one major feature per release: mood, initiative, tools, hearing, seeing, live replies, photos, voice, web, contacts, messages and groups are planned — the [Roadmap](docs/ROADMAP.md#planned-phases) is the order.

## Architecture

```mermaid
graph TB
    subgraph App[smlq_sfw single process]
        Bus[aw::tobus::InProcessBus]
        TG[Telegram Channel / TDLib]
        Brain[Brain / Orchestrator]
        Clients[HTTP service adapters]
        Store[SQLite store]
        TG -->|MessageReceivedEvent| Bus
        Bus -->|subscribes| Brain
        Brain -->|SendMessageCommand| Bus
        Bus -->|dispatch| TG
        Brain --> Clients
        Brain --> Store
    end
```

The design behind this picture: [Architecture](docs/ARCHITECTURE.md).

## Tech Stack

- **Language:** C++23
- **Build:** Make, CMake, Ninja, Conan
- **Telegram:** TDLib (userbot, QR or phone-code auth)
- **LLM:** Gemma 3 12B IT abliterated via llama.cpp for replies (port 6969; local GGUF + mmproj files) and nomic-embed-text-v1.5 for embeddings (a second server, 768 dimensions)
- **Photos:** ComfyUI (Flux 2 Klein, Krea2)
- **Voice:** Piper over Wyoming (TCP 10200); OGG/Opus encoded in process with libopus and libogg; notes cached on disk by content; `record_audio` sends one to the husband alone
- **Memory:** SQLite (future: PostgreSQL)
- **Containerization:** Docker

## Quick Start

The base and one mode file are the only input — copy the mode's template and fill `telegram.api_id` and `telegram.api_hash`.

```bash
cp app/config.local.json.example app/config.local.json # telegram.api_id and telegram.api_hash
make ext-deps PRESET=clang-22-libcxx-debug     # msvc-debug on Windows
make deps PRESET=clang-22-libcxx-debug         # clones ../tpl and ../tobus beside the checkout if missing
make build PRESET=clang-22-libcxx-debug
make test PRESET=clang-22-libcxx-debug
make smoke PRESET=clang-22-libcxx-debug        # --version and --help, no credentials
make local-run PRESET=clang-22-libcxx-debug    # the bot itself: QR login in the terminal
```

Every other way to run — the release image, the development container, the WireMock double: [Deployment](docs/DEPLOYMENT.md#ways-to-run).

## Documentation

- [Architecture](docs/ARCHITECTURE.md) — the index to the design pages below
- [Event flow](docs/EVENT_FLOW.md) — a message from the TDLib update to the reply, the lane that orders the turns, and the proactive and deferred producers
- [Modules](docs/MODULES.md) — the source tree, the dependency graph, the layer rule, and the platform layer
- [Domain boundaries](docs/DOMAIN_BOUNDARIES.md) — the two seams, the `src/` ladders, the tool contract, and how an
  event is added
- [Composition](docs/COMPOSITION.md) — constructor injection, the current seams, and the two halves of `app/`
- [The model client](docs/LLM.md) — the reply contract, its retries and error codes, the embeddings and the speech client
- [Configuration](docs/CONFIGURATION.md) — the config files, every key, default, validation rule, and secret policy
- [Deployment](docs/DEPLOYMENT.md) — the ways to run, the release image in Compose with a model server, first login, proxy, session storage, and backups and restore
- [Memory](docs/MEMORY.md) — the conversation database, its schema, retention and nightly backup, and the bounded reply prompt
- [Running locally](docs/LOCAL.md) — the bot built on the host, the development container, and a host-run bot against the WireMock double or a containerised model server
- [Docker Compose](docs/DOCKER.md) — the scenarios and their rules, the overlays, profiles and external services, the observability dashboards
- [Runtime](docs/RUNTIME.md) — CLI flags, build metadata, exit codes, logs, health, and metrics
- [AI evals](docs/EVALS.md) — the on-demand model regression suite for prompts, persona, recall, tools and the confirmation behaviour
- [Fuzzing](docs/FUZZING.md) — the libFuzzer targets over the config, export, model-answer and text-splitting parsers
- [Development](docs/DEVELOPMENT.md) — toolchains, presets, Make targets, Conan, lint, coverage, and local workflow
- [Contributing](docs/CONTRIBUTING.md) — contribution and pull request expectations
- [Security](SECURITY.md) — what is a vulnerability here and how to report one
- [Coding conventions](docs/CODING_CONVENTIONS.md) — logging, formatting, errors, types, processes, comments and the rules every test follows
- [Dependencies](docs/DEPENDENCIES.md) — dependency versions, what is pinned and what floats, and license obligations
- [Roadmap](docs/ROADMAP.md) — the phases not built yet, one release and one major feature each, one plan per phase under `todo/`
- [Domain rules](docs/DOMAIN_RULES.md) — every access, filter, rate and content rule by stable `RULE-*` ID, with the test that pins it
- [E2E scenarios](docs/E2E_SCENARIOS.md) — the executable verification catalog: one file per domain under `docs/e2e/`, every case stating its inputs and its assertions on the reply, the database, `/metrics` and `/health`, the log and the journal, tagged `[auto-e2e]` or `[manual-live]`
- [Debt](docs/DEBT.md) — every deliberate shortcut, its ceiling and upgrade path, generated from the markers
- [API reference](https://ai-warevo.github.io/smlq_sfw/docs/) — every file's role, rendered from the source's `@file` blocks by `make docs` and published with the [coverage report](https://ai-warevo.github.io/smlq_sfw/coverage/) on every push to `main`

## License

MIT
