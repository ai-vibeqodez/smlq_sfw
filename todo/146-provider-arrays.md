# 146 — core,infra,config: the model endpoints are ordered arrays

**Status: decided, not implemented.**

## Why

One endpoint per model kind means one rate limit, one quota and one outage decides a reply. The `0,1,N` design replaces
`llm.endpoint` and `llm.embedding_endpoint` with ordered arrays: index 0 is primary, and on rate limit, quota, timeout
or unavailability the client tries 1, 2, …, N-1 in order. Local development stays one entry per array, so today's
behaviour is unchanged.

## Acceptance Criteria

1. `core` gains one `ProviderConfig{name, endpoint, api_key, model, dimension?}` used by both `llm.providers` and
   `llm.embedding_providers`; `name` is unique, lowercase `[a-z0-9-]`, at most 32 characters; endpoint uses the
   existing URL rules; api_key is held as `platform::SecretString`; an empty api_key omits the `Authorization` header
   (the local llama.cpp case); `dimension` is embedding-only and optional.
2. Both arrays hold 1–8 entries and are non-empty when the feature is enabled; index order is priority. The chat client
   and the embedding client share one fallthrough loop — no tier flag and no separate fallback branch.
3. Fallthrough triggers are `402`, `429`, `408`, `5xx`, a connect failure and a timeout; `400`, `401` and `403` are
   terminal (a config error is not masked) with the provider name in one `Error`, never the key. When every entry is
   exhausted the call fails with the existing unavailable error; no new error code.
4. The resolved provider's `name` is recorded in the trace and is the only label of
   `llm_provider_requests_total{provider,status}` (`ok|fallthrough|error`); the api_key is never logged, metricked or
   traced, and `app/src/config_loader.cpp` wipes it at shutdown like the other secrets.
5. Embedding guard: a response's dimension is validated against the resolved provider's configured dimension; every
   stored vector keeps its own model and dimension, and search filters on the currently resolved model+dimension, so
   two vector spaces are never compared. The fallback's cost — vectors written by the previous provider are invisible
   until re-embedded — is stated in `docs/MEMORY.md` § Recall and marked with a `ponytail:` ceiling.
6. The schema replaces `llm.endpoint`/`llm.model`/`llm.embedding_endpoint`/`llm.embedding_model`; `llm.use_mock` and
   `llm.system_prompt` stay at the `llm` level; `app/config.base.json` ships one-entry arrays (`local-gemma`,
   `local-nomic`) that preserve today's local values; a config that still carries a legacy key is a startup validation
   error naming the replacement (no silent alias).
7. Tests: config parse/validation (unique names, URL, 1–8, optional key, legacy rejected, the base config parses), the
   fallthrough order and each trigger, a terminal 4xx, the all-exhausted path, the embedding dimension mismatch, the
   secret wipe and the trace's provider name.
8. `docs/CONFIGURATION.md` (§ Keys, § Adding a setting, § What a reload applies), `docs/LLM.md` (fallthrough,
   deadlines), `docs/MEMORY.md` (the embedding rows) and `docs/DOCKER.md` (if a profile names the setting) describe the
   arrays.
9. `make test PRESET=gcc-15-debug` passes.
10. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
11. One commit: `feat(core,infra,config): the model endpoints are ordered arrays`, deleting this task file.

## Files

1. `lib/core/include/core/config/`, `lib/core/src/config/`, `lib/core/tests/config_test.cpp`, `app/config.base.json`,
   `app/src/config_loader.cpp`.
2. `lib/core/include/core/llm/llm_client.hpp`, `lib/infra/llm/` (the resolver and the shared fallthrough),
   `lib/infra/llm/tests/`.
3. `docs/CONFIGURATION.md`, `docs/LLM.md`, `docs/MEMORY.md`, `docs/DOCKER.md`, `docs/ROADMAP.md`.

## Dependencies

- None: it replaces the config shape; before 147 (the caps), 149 and 150 (the candidates run on top of it).

## Out of scope

- Per-provider caps — task 147.
- Prompt-cache stability — task 148.
- Task pinning: no delivered caller needs a fixed provider; an optional `GenerateRequest.preferred_provider` and one
  config key arrive only when one does.
- Load balancing or parallel calls: strict order only.
- A second embedding space or a vector extension.
