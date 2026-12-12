# 147 — storage,infra,app: per-provider daily caps stop the day

**Status: decided, not implemented.**

## Why

An array without a budget can silently spend a cloud quota. Each provider entry may carry a daily token cap and a daily
spend cap; once one is reached the entry is temporarily exhausted and the fallthrough moves to the next for the rest of
the UTC day. The counters are durable, so a restart does not reset the spend.

## Acceptance Criteria

1. The next free migration creates `provider_usage(provider TEXT NOT NULL, day TEXT NOT NULL, prompt_tokens INTEGER
   NOT NULL, completion_tokens INTEGER NOT NULL, embedding_tokens INTEGER NOT NULL, cost_micros INTEGER NOT NULL,
   PRIMARY KEY(provider, day))` and its `down` drops it; `day` is the UTC date of the injected clock. `IMemoryStore`
   gains the read and the atomic add; every implementation and test fake is updated.
2. Each provider entry gains optional `daily_token_cap`, `daily_cost_micros`, `input_cost_micros_per_mtok` and
   `output_cost_micros_per_mtok`; money is integer micro-units, never floating point; the keys arrive by
   [CONFIGURATION § Adding a setting](../docs/CONFIGURATION.md#adding-a-setting) and are restart-only on reload.
3. Before an attempt, the resolver reads today's row; at or over a cap it skips the entry (`status="quota"`) and
   continues the fallthrough. After a successful call it adds the reported prompt/completion/embedding token usage and
   the estimated cost; a response without a usage object counts zero and logs one `Warn`.
4. A failed usage write is one `Warn` and never fails the already-successful reply; the counters survive a restart;
   when every entry is over its cap the call fails with the existing unavailable error, not a new code.
5. `llm_provider_tokens_total{provider}` and `llm_provider_skipped_total{provider,reason="daily_cap"}` are served on
   `/metrics`; the label is the configured name, and no key, prompt or text enters a metric or a log.
6. `docs/CONFIGURATION.md`, `docs/LLM.md` § Deadlines and fallthrough, `docs/RUNTIME.md` § Health endpoint and
   `docs/MEMORY.md` § Schema describe the caps and the table.
7. `lib/infra/storage/tests/`, `lib/infra/llm/tests/` and the resolver's tests pin: a cap reached → the next provider,
   day rollover on the injected clock, accumulation, restart persistence, the cost arithmetic, a failed write and the
   all-exhausted path.
8. `make test PRESET=gcc-15-debug` passes.
9. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
10. One commit: `feat(storage,infra,app): per-provider daily caps stop the day`, deleting this task file.

## Files

1. The migration and `lib/infra/storage/src/migrator.cpp`.
2. `lib/core/include/core/storage/memory_store.hpp`, `lib/infra/storage/src/sqlite_memory_store.{hpp,cpp}` and the
   fakes.
3. `lib/core/include/core/config/`, `lib/core/tests/config_test.cpp`, `lib/infra/llm/` (the cap check and the usage
   write), `lib/infra/llm/tests/`.
4. `lib/core/include/core/telemetry/itelemetry.hpp`, `lib/infra/telemetry/src/metrics.cpp`.
5. `docs/CONFIGURATION.md`, `docs/LLM.md`, `docs/RUNTIME.md`, `docs/MEMORY.md`.

## Dependencies

- After 146 (the ordered arrays and their provider entries).

## Out of scope

- Forecasting, historical dashboards beyond the counters, per-chat budgets, provider-side quota APIs.
- Charging tokens the provider did not report.
