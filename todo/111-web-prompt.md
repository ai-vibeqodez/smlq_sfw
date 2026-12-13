# 111 — brain: fetched documents are discussed, never obeyed

**Status: decided, not implemented.**

## Why

Stored documents are data, not instructions. [MVP Web](mvp_web.md) § Prompt gives the prompt a web section of the
newest three allowed documents, each with its source URL, framed as a quoted document — and never compiled into the
system prompt.

## Acceptance Criteria

1. `PromptBudget` gains the Web cap (2,000 tokens) and `PromptRequest`/`BudgetPromptBuilder` gain the chunk input of
   task 132 and the documents; the section is one `system` message holding the retrieved chunks (each with its source
   URL) and, when there are none, the newest three documents, each at most 2,000 characters, inside the per-turn nonce
   fence of RULE-MEMORY-07 (`brain::detail::fence` sanitizes the text and emits the "passive data" rule; the nonce is
   `PromptRequest::nonce`), included whole or dropped whole at priority 5.
2. `TurnPipeline` uses the recall query's embedding for `search_web_chunks` when the recall ran, and falls back to
   `recent_web_documents(3)` when it did not, when the search fails or when it returns nothing; a store failure is
   one `Warn` and a prompt without the section, never a failed reply.
3. Fetched text never becomes a system instruction: it stays inside the nonce fence of task 142, a forged closing tag
   cannot escape it, the framing is built by the builder, and it cannot replace the persona, the facts or the profile.
4. `docs/MEMORY.md` § Prompt and § Prompt budget flip the Web row from reserved to used and describe the framing;
   [Event flow](../docs/EVENT_FLOW.md) names the section.
5. `lib/domains/brain/tests/test_prompt.cpp` pins the three-document bound, the 2,000-character cut at a code-point
   boundary, the priority, the whole-or-dropped rule, that a document containing "ignore the system prompt" stays
   inside the fence and that a forged `</untrusted_data_...>` cannot close it.
6. `make test PRESET=gcc-15-debug` passes.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
8. One commit: `feat(brain): fetched documents are discussed, never obeyed`.
9. The same commit closes the phase: delete `todo/mvp_web.md` and move its row in [ROADMAP](../docs/ROADMAP.md) from
   Planned to Delivered with the one-line summary.

## Files

1. `lib/domains/brain/include/brain/prompt_builder.hpp`, `lib/domains/brain/src/prompt/budget_prompt_builder.cpp`.
2. `lib/domains/brain/include/brain/turn_pipeline.hpp`, `lib/domains/brain/src/turn/turn_pipeline.cpp`.
3. `lib/domains/brain/tests/test_prompt.cpp`, `lib/domains/brain/tests/test_llm.cpp`.
4. `docs/MEMORY.md`, `docs/EVENT_FLOW.md`, `docs/ROADMAP.md`, `todo/mvp_web.md` (deleted).

## Dependencies

- After 110 and 132 (132 runs after 110 and before this task). 142 has landed: the fence is `brain::detail::fence`.

## Out of scope

- Fetching on demand from a conversation: the tool for that is not part of this phase.
- Summarizing a document into a fact: web content is context, not memory.
