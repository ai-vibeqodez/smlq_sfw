# 187 — core: split the provider-usage counters out of IMemoryStore

**Status: decided, not implemented.**

## Why

Interface segregation: `core::IMemoryStore` is one interface of 26 methods over ten table areas, and the one consumer
outside the memory paths takes the whole conversation store for two of them. Every new table area widens the LLM
client's dependency and its fake — and the provider caps are the one part of `IMemoryStore` with no relation to a chat.

- `lib/core/include/core/storage/memory_store.hpp:177-336`: messages, embeddings, facts, personality, mood, attitude,
  notes, web documents, web chunks and the provider-usage counters, in one interface.
- `infra::llm::LlamaClient` stores a `std::shared_ptr<core::IMemoryStore> memory_`
  (`lib/infra/llm/include/llm/llama_client.hpp:100,139`), and `ProviderUsageContext::memory` is the same type
  (`lib/infra/llm/src/provider_fallthrough.hpp:101`). The client calls exactly two methods, `provider_usage` (`:122`)
  and `add_provider_usage` (`:154`); its own comment says why: "`memory` holds the daily provider counters"
  (`llama_client.hpp:96`).
- The test fake is the cost: `lib/infra/llm/tests/usage_memory_store.hpp` is 168 lines, `:37-135` of them stubs for the
  24 methods the client never calls; `app/tests/memory_writer_fixture.hpp:36` carries a second 26-method `FakeStore`.

## Acceptance Criteria

1. `core/storage/provider_usage_store.hpp` declares `class IProviderUsageStore` with the two methods and holds
   `core::ProviderUsage`, moved from `memory_store.hpp:166-173`.
2. `IMemoryStore` inherits `IProviderUsageStore`: every caller through `IMemoryStore` compiles unchanged and
   `SqliteMemoryStore` needs no edit (`sqlite_memory_store.hpp:90-94` become overrides of the base).
3. `LlamaClient` and `ProviderUsageContext` take `std::shared_ptr<core::IProviderUsageStore>`;
   `app/src/wiring/graph.cpp:190-191,360-365` passes `graph->memory` (an implicit upcast).
4. `usage_memory_store.hpp` becomes an `IProviderUsageStore` fake under 50 lines; the four cases in
   `provider_caps_test.cpp` (`:131,166,196,225`) are unchanged.
5. No behaviour change — same object, same calls, a narrower static type: `grep -rn 'IMemoryStore' lib/infra/llm/`
   finds nothing; `provider_caps_test.cpp`, `provider_test.cpp` and the storage tests pass unchanged, pinning the cap
   semantics (a zero cap, a missing row, a refused read, a refused write).
6. `docs/COMPOSITION.md` § Current seams: the `infra::llm::LlamaClient` row (`:47`) names `core::IProviderUsageStore`
   beside the transport and options; `docs/MEMORY.md:32,41` name the two methods on `IMemoryStore` and stay true
   through inheritance — re-point them to the base in the same commit.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. `make test PRESET=gcc-15-debug`, and on Windows `make test PRESET=msvc-debug`: a `core` header every preset
   compiles changes.
9. One commit: `refactor(core): split the provider-usage counters out of IMemoryStore`, deleting this task file.

## Files

1. `lib/core/include/core/storage/provider_usage_store.hpp` (new), `memory_store.hpp`.
2. `lib/infra/llm/include/llm/llama_client.hpp`, `lib/infra/llm/src/llama_client.cpp` (the constructor, `:53`),
   `lib/infra/llm/src/provider_fallthrough.hpp`.
3. `lib/infra/llm/tests/usage_memory_store.hpp`; `provider_caps_test.cpp` and `provider_test.cpp` (unchanged cases).
4. `app/src/wiring/graph.cpp`.
5. `docs/COMPOSITION.md`, `docs/MEMORY.md`.

## Dependencies

- 178 (skip the `provider_usage` write for an uncapped provider) touches the same two calls in
  `provider_fallthrough.hpp:121-159`, from the cost side: independent — either order; if 187 lands first, 178's write
  condition moves with the calls, and the slim fake keeps the `reads`, `writes`, `fail_read` and `fail_write` members
  178's cases script.
- #8/#10 (task 154, the PostgreSQL cutover): the seam stays whatever store answers it; the store behind it is untouched.
- No `ponytail:` marker moves.

## Out of scope

- Splitting the other eight areas of `IMemoryStore` (notes, web, mood, …): only the one consumer outside the memory
  paths is relieved.
- The cap semantics and the fallthrough loop (178's).
- `app/tests/memory_writer_fixture.hpp`'s `FakeStore`: it scripts the writer's calls and stays whole.
- A second connection for the counters: the same `SqliteMemoryStore` object answers them.
