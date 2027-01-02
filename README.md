# ❤️ aw::smlq_sfw

> **Virtual Wife** — Samantha Lambarquni, an AI character living in a C++23 Telegram bot: it logs in like a person, answers only the people it should, and replies from a local model. Trigger word: `smlq_sfw`.

[![C++23](https://img.shields.io/badge/C++-%2300599C.svg?logo=c%2B%2B&logoColor=white)](https://cppreference.com)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Coverage](https://raw.githubusercontent.com/ai-warevo/smlq_sfw/refs/heads/badges/coverage.svg)](https://ai-warevo.github.io/smlq_sfw/coverage/)
<br />
[![PR Build](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_pr__main.yml/badge.svg)](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_pr__main.yml)
[![Release](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_wfd__release.yml/badge.svg)](https://github.com/ai-warevo/smlq_sfw/actions/workflows/on_wfd__release.yml)

## What it is

`smlq_sfw` is a self-hosted character for Telegram. It signs in as your own Telegram account — a userbot, not a bot token — answers only the people it should, remembers the conversation, and generates replies with local models. Your credentials, session and model files stay on your machine. It is a single-owner assistant, not a public or multi-user service.

## What it does

- **Telegram login** — QR, a phone code or a 2FA password, in the terminal; the session is cached on disk, so it happens once ([Deployment](docs/DEPLOYMENT.md#first-time-login)).
- **Answers only who it should** — default deny: the husband plus the contacts Telegram names, and nothing else; every rule is a `RULE-*` ID in [Domain rules](docs/DOMAIN_RULES.md).
- **Replies from a local model** — llama.cpp over the OpenAI-compatible API, typing simulation and a natural pause first, and a fixed fallback when a generation fails, so a question is never left unanswered ([Event flow](docs/EVENT_FLOW.md)).
- **Remembers the conversation** — every accepted message and delivered reply is in one SQLite file; the reply is built from the newest 24 messages inside the 8,192-token budget, and a burst of messages gets one answer ([Memory](docs/MEMORY.md)).
- **Recalls older conversations** — each message is embedded by a second local model, and the replies' prompt gains up to 8 similar older messages of that chat inside a 2,200-token section; a failed embedding or search only costs the recall, never the reply ([Memory § Recall](docs/MEMORY.md#recall)).
- **Observable** — `/health`, `/ready` and `/metrics` on one local port, ready for Prometheus ([Runtime](docs/RUNTIME.md#health-endpoint)).
- **One binary, one config** — flags, a base file and its per-mode override, nothing ambient; the release image runs it read-only with the state on a volume ([Deployment](docs/DEPLOYMENT.md#ways-to-run), [Docker Compose](docs/DOCKER.md#development-and-production-compose)).

## Requirements

- **Telegram:** a personal Telegram account and API credentials from [my.telegram.org](https://my.telegram.org/apps), plus your numeric user id. This is a userbot, so it signs in to that account; do not use a public account for it. QR login is the default.
- **Runtime:** Docker Engine with Compose v2 runs the model servers and, in the production profile, the bot. The Make targets also use GNU make and Python 3.
- **Build from source:** a supported compiler toolchain or the development container, which carries the pinned tools. [Development](docs/DEVELOPMENT.md#toolchains-and-presets) lists the presets.
- **Models:** the reply model + projector, embedding model and reranker are local GGUF files supplied by the operator; they are not in Git or in the image. Put them in `data/llm`; [Docker Compose](docs/DOCKER.md#profiles) lists the current files, aliases, dimensions and SHA-256 values, and [AI evals](docs/EVALS.md#model-candidates) records the sources of the evaluated models. Photos additionally need the ComfyUI model files; Piper downloads its voice on first use.
- **Hardware:** the default reply placement uses a CUDA GPU and needs host RAM as well; CPU placements are available (`COMPOSE_LLM_BRAIN=cpu`, `COMPOSE_LLM_EMBED=cpu`), with the fit and limits in [Docker Compose](docs/DOCKER.md#profiles).

## Quick start

### Build and test (no credentials or models needed)

With a supported toolchain installed:

```bash
make ext-deps PRESET=clang-22-libcxx-debug
make deps PRESET=clang-22-libcxx-debug
make build PRESET=clang-22-libcxx-debug
make test PRESET=clang-22-libcxx-debug
make smoke PRESET=clang-22-libcxx-debug
```

On Windows use `PRESET=msvc-debug`. If the host toolchain is not installed, the development container carries it; see [Running locally](docs/LOCAL.md).

### Run the bot

1. Copy the local mode file and fill in `telegram.api_id`, `telegram.api_hash` and `telegram.husband_user_id`; set `telegram.tdlib_db_key` to a generated key (`openssl rand -hex 32`) before the first login. Use `telegram.phone` for code login if you do not want QR.
2. Put the model files in `data/llm` and load them into the Docker volume with `make local-models`.
3. Start the bot and the local model servers:

```bash
cp app/config.local.json.example app/config.local.json   # edit the Telegram fields
make local-models                                         # once per host, after placing the GGUFs
make local                                                # model servers, dashboards, and the host bot
```

The first login prints a QR code in the terminal. The default reply placement uses a CUDA GPU; pass `COMPOSE_LLM_BRAIN=cpu` / `COMPOSE_LLM_EMBED=cpu` for CPU placements, and `COMPOSE_LLM_OBS=0` to omit the dashboards. If you do not have the host toolchain, copy `app/config.local-docker.json.example` to `app/config.local-docker.json` (same Telegram fields) and use `make local-docker` instead; the bot is built and run inside the development container ([Running locally](docs/LOCAL.md)).

The model files are deployment data, not a fixed part of the bot: the current shipped defaults are in [Docker Compose](docs/DOCKER.md#profiles), and [Replacing a model](docs/DEPLOYMENT.md#replacing-a-model) explains how to change them without changing provider ids or the API. The full production route, including a release image and the first-login service stop, is in [Deployment](docs/DEPLOYMENT.md#ways-to-run).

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
- **LLM:** local llama.cpp servers over the OpenAI-compatible API for replies, embeddings and reranking. The current model files and dimensions are deployment values in [Docker Compose](docs/DOCKER.md#profiles), replaceable through [Deployment](docs/DEPLOYMENT.md#replacing-a-model); they are not part of the request contract.
- **Photos:** ComfyUI
- **Voice:** Piper over Wyoming (TCP 10200); OGG/Opus encoded in process with libopus and libogg; notes cached on disk by content; `record_audio` sends one to the husband alone
- **Memory:** SQLite (future: PostgreSQL)
- **Containerization:** Docker

## Documentation

**Run and operate**

- [Configuration](docs/CONFIGURATION.md) — the config files, every key, default, validation rule, and secret policy
- [Deployment](docs/DEPLOYMENT.md) — the ways to run, the release image, first login, session storage, backups and restore
- [Running locally](docs/LOCAL.md) — the bot on the host or in the development container, and the WireMock test double
- [Docker Compose](docs/DOCKER.md) — the scenarios, profiles, external services and model files

**Understand the bot**

- [Architecture](docs/ARCHITECTURE.md) — the index to the design pages below
- [Event flow](docs/EVENT_FLOW.md) — a message from TDLib to the reply, the lane, and the proactive and deferred producers
- [Modules](docs/MODULES.md) — the source tree, dependency graph, layer rule, and platform layer
- [Domain boundaries](docs/DOMAIN_BOUNDARIES.md) — the seams, the `src/` ladders, the tool contract, and how an event is added
- [Composition](docs/COMPOSITION.md) — constructor injection, the seams, and the two halves of `app/`
- [The model client](docs/LLM.md) — the reply contract, retries and error codes, embeddings and speech
- [Memory](docs/MEMORY.md) — the conversation database, schema, retention, backups and the bounded reply prompt
- [Runtime](docs/RUNTIME.md) — CLI flags, build metadata, exit codes, logs, health, and metrics
- [Domain rules](docs/DOMAIN_RULES.md) — every access, filter, rate and content rule by stable `RULE-*` ID
- [Roadmap](docs/ROADMAP.md) — every delivered phase, the release, and the ideas beyond the plans

**Develop and contribute**

- [Development](docs/DEVELOPMENT.md) — toolchains, presets, Make targets, Conan, lint, coverage, and local workflow
- [Contributing](docs/CONTRIBUTING.md) — contribution and pull request expectations
- [Coding conventions](docs/CODING_CONVENTIONS.md) — logging, formatting, errors, types, processes, comments and test rules
- [E2E scenarios](docs/E2E_SCENARIOS.md) — the executable scenario catalog under `docs/e2e/`
- [AI evals](docs/EVALS.md) — the on-demand model regression suite and the recorded model comparisons
- [Fuzzing](docs/FUZZING.md) — the libFuzzer targets over the config, model-answer, text-splitting, web-page, feed and MCP-server-answer parsers
- [Dependencies](docs/DEPENDENCIES.md) — dependency versions, what is pinned and what floats, and licence obligations
- [Debt](docs/DEBT.md) — every deliberate shortcut, its ceiling and upgrade path
- [API reference](https://ai-warevo.github.io/smlq_sfw/docs/) — every file's role, rendered from the source's `@file` blocks by `make docs`, and published with the [coverage report](https://ai-warevo.github.io/smlq_sfw/coverage/) on every push to `main`

**Learn more**

- [Security](SECURITY.md) — what is a vulnerability here and how to report one

## License

MIT
