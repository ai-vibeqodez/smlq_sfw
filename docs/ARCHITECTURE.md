# smlq_sfw Architecture

This is the entry point to the design documentation and the main page of the generated reference. Each topic lives on
exactly one page; this page only says where.

## The design pages

| You are looking for | Page |
|---|---|
| what happens to a message, end to end — the lane, the proactive and deferred turns | [Event flow](EVENT_FLOW.md) |
| the source tree, the dependency graph, the layer rule and the platform layer | [Modules](MODULES.md) |
| the seams between domains, the `src/` ladders, the tool contract and the bus rules | [Domain boundaries](DOMAIN_BOUNDARIES.md) |
| constructor injection, the composition root and the current seams | [Composition](COMPOSITION.md) |
| the model, speech and image clients — protocol, retries and error codes | [The model client](LLM.md) |
| the settings files, how they are read, and what a reload applies | [Configuration](CONFIGURATION.md) |
| logs, metrics, health, turn traces, the command line and exit codes | [Runtime](RUNTIME.md) |
| toolchains, the gate, the lock, sanitizers and coverage | [Development](DEVELOPMENT.md) |
| what is pinned, what floats, and every dependency's licence | [Dependencies](DEPENDENCIES.md) |

## How this is organised

- A change starts at the page that owns the topic; that page names the rule.
- The per-file tree is generated from the source: `make docs` renders every `.hpp` and `.cpp` under `app/` and `lib/`
  from its `/** @file */` block ([Modules § Directory structure](MODULES.md#directory-structure)).
- A fact lives once. When two pages need it, one owns it and the other links it.
