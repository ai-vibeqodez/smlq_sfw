# 148 — brain: the static prompt prefix is byte-stable

**Status: decided, not implemented.**

## Why

llama.cpp's local KV cache and cloud prompt caching only hit while the request prefix is invariant. Today the persona,
the tool schemas and per-turn state are assembled in one pass, so a schema-formatting sentence inside `llm.system_prompt`
or any dynamic text placed before a static block breaks the prefix on every turn. Keeping the static part first and
identical lets the local server reuse its cache and a cloud provider charge its cached-prefix rate.

## Acceptance Criteria

1. `BudgetPromptBuilder` emits one static prefix first and byte-identical on every turn until a config reload: the
   configured persona/system prompt plus the static tool schemas of the round's exposure. All per-turn state (mood,
   timestamp, recall frames, facts, the approved profile, the recent window, the web section) comes after it; the
   prefix is never re-emitted among the dynamic blocks.
2. The dynamic sections keep their existing order, budget priorities and whole-or-dropped rules; the prefix is not a
   budgeted section and the prompt-budget table is unchanged.
3. Any JSON-reply formatting instruction is removed from the static `llm.system_prompt` (audit `app/config.base.json`)
   and added only to the schema-constrained requests (facts, mood, query rewrite) after the prefix; a reply request
   carries no schema instruction.
4. `lib/domains/brain/tests/test_prompt.cpp` pins: two turns with different mood, recall and facts produce identical
   leading prefix bytes; a structured request carries the prefix first and its formatting instruction after it; a
   config reload changes the prefix; the budget and the section order are unchanged.
5. `docs/LLM.md` (reply contract and caching) and `docs/MEMORY.md` (prompt order) describe the invariant; no new metric,
   setting or error code.
6. `make test PRESET=gcc-15-debug` passes.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. One commit: `feat(brain): the static prompt prefix is byte-stable`, deleting this task file.

## Files

1. `lib/domains/brain/include/brain/prompt_builder.hpp`,
   `lib/domains/brain/src/prompt/budget_prompt_builder.cpp`, `lib/domains/brain/tests/test_prompt.cpp`.
2. `app/config.base.json` (the `llm.system_prompt` audit).
3. `docs/LLM.md`, `docs/MEMORY.md`.

## Dependencies

- After 142 (the same builder area); before 149, so the model comparison uses a stable prefix.

## Out of scope

- Cache-hit telemetry or a provider cache knob: llama.cpp caches by itself and a cloud provider needs no new key here.
- Reordering the budgeted sections or changing the budget table.
- A prompt version hash or a cache namespace.
