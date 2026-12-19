# 178 — llm: skip the provider_usage write when the provider has no cap or rate

**Status: decided, not implemented.**

## Why

Every successful `generate`, `embed` and stream ends with `add_provider_usage` — one autocommit upsert on the store's
connection, on the lane's thread, before the model's answer reaches the turn. The pre-attempt read runs only for a
provider with a cap, but the write runs for every provider, and the shipped providers carry neither a cap nor a rate:
their rows are all-zero and no code path reads them. That is 6–9 commits per exchange (both stored embeddings, the
query embed, the rewrite, the completion, the tails) for nothing, each a sync of the WAL. It binds on every deployment
that leaves the default providers as they are, and it grows with the model calls a turn makes. The expected effect is
one store commit fewer per model call; dashboards lose nothing, since tokens are read from
`llm_provider_tokens_total`, not from the table.

- `lib/infra/llm/src/provider_fallthrough.hpp:121` — the read only when `daily_token_cap || daily_cost_micros`;
  `:151-159` — the write whenever `usage.memory` is set, whatever the provider configured.
- `app/src/wiring/graph.cpp:189-191` — the client is always built with the store; `app/config.base.json`
  (`llm.providers`, `llm.embedding_providers`) — no cap and no rate on the shipped providers.
- `lib/infra/storage/src/sqlite_provider_usage.cpp:25-31` and `:70-88` — the autocommit upsert;
  `lib/infra/storage/src/database.cpp:56-64` — the default `synchronous` that syncs each one.
- `lib/infra/llm/src/llama_client.cpp:69-79`, `:118-130`, `:164-172` — every call goes through the loop;
  `provider_fallthrough.hpp:119-139` is the row's only reader; `:144-146` reports the tokens from the metric.
- `lib/infra/llm/tests/provider_caps_test.cpp:156-157` and `:246-261` — the write for an uncapped provider is
  pinned today; `docs/e2e/providers.md` E2E-PROVIDER-02 asserts a row for the uncapped `fallback`.

## Acceptance Criteria

1. `run_provider_fallthrough` writes only when the provider configures at least one of `daily_token_cap`,
   `daily_cost_micros`, `input_cost_micros_per_mtok`, `output_cost_micros_per_mtok` — the predicate the read needs,
   widened by the two rates so a cost-only configuration keeps accumulating its cost. The Warn `provider response has
   no usage` follows the same condition. No new setting.
2. `lib/infra/llm/tests/provider_caps_test.cpp`: an uncapped, unrated provider's successful `generate` and `embed`
   make no `add_provider_usage` call (`UsageMemoryStore::writes == 0`) and log no usage Warn; a capped provider's row
   still accumulates (the existing cases); the rate-only accumulation case (`:192-219`) is unchanged; the failed-write
   case (`:246-261`) moves to a capped provider and still pins the one Warn.
3. `docs/e2e/providers.md` E2E-PROVIDER-02 updates its `db:` Assert: `provider_usage` holds the capped `primary`'s
   row with `prompt_tokens > 0` and `completion_tokens > 0`, and no row for the uncapped `fallback`.
4. Measure: `memory_save_total` per exchange on a default-configuration run, before and after — it drops by the
   number of model calls.
5. `docs/LLM.md` § Fallthrough ("After a successful call the reported prompt and completion tokens … are added") and
   `docs/MEMORY.md` § Schema (`provider_usage`) say the row is kept for a provider with a cap or a rate;
   `docs/CONFIGURATION.md` is unchanged.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
7. One commit: `perf(llm): skip the provider_usage write when the provider has no cap or rate`, deleting this task
   file.

## Files

1. `lib/infra/llm/src/provider_fallthrough.hpp` — `run_provider_fallthrough`.
2. Tests: `lib/infra/llm/tests/provider_caps_test.cpp` (`usage_memory_store.hpp` needs no change).
3. Docs: `docs/LLM.md`, `docs/MEMORY.md`, `docs/e2e/providers.md`.

## Dependencies

- 187 (core: split the provider-usage counters out of `IMemoryStore`) later moves the same two calls to a narrower
  interface — independent; land in either order, and if 187 lands first the condition moves with the calls.
- 177 and 182 remove or cheapen the other commits of an exchange; none of the three depends on another. With #8/#10
  (the cutover, task 154) the table moves with the backend.
- `docs/DEBT.md`: no marker is paid.

## Out of scope

- Coalescing the adds in memory for a capped provider (a flush before the next cap read and on `stop()`) — more code
  for the same win; a durable row for an uncapped provider is given up on purpose.
- The per-call statement prepare (microseconds) and the cap check's own read.
- Caching the usage row in the client (187's interface is the place for that, if ever).
