# 111 — brain: fetched documents are discussed, never obeyed

**Status: decided, not implemented.**

## Why

Stored documents are data, not instructions. [MVP Web](mvp_web.md) § Prompt gives the prompt a web section of the
newest three allowed documents, each with its source URL, framed as a quoted document — and never compiled into the
system prompt.

## Acceptance Criteria

1. Task 132 landed the Web cap (2,000 tokens), the chunk and document inputs of `PromptRequest`, the section's
   rendering — one `system` message holding the retrieved chunks (each with its source URL) and, when there are none,
   the newest three documents, each at most 2,000 characters, inside the per-turn nonce fence of RULE-MEMORY-07
   (`brain::detail::fence` sanitizes the text and emits the "passive data" rule; the nonce is `PromptRequest::nonce`),
   included whole or dropped whole at priority 5 — and its tests in `test_prompt_web.cpp`; this task consumes it as it
   is and pins what it left open: the documents' 2,000-character cut at a code-point boundary, the three-document
   bound and the priority as prose already states them.
2. Task 132 landed `TurnPipeline`'s reuse of the recall query's embedding for `search_web_chunks`, the fallback to
   `recent_web_documents(3)` when recall did not run, the search failed or returned nothing, and the one `Warn` per
   store failure with the reply never failing; this task keeps it pinned and changes nothing in the pipeline.
3. Fetched text never becomes a system instruction: it stays inside the nonce fence of task 142, a forged closing tag
   cannot escape it, the framing is built by the builder, and it cannot replace the persona, the facts or the profile.
4. `docs/MEMORY.md` § Prompt and § Prompt budget flip the Web row from reserved to used and describe the framing;
   [Event flow](../docs/EVENT_FLOW.md) names the section.
5. `lib/domains/brain/tests/test_prompt_web.cpp` — where task 132 put the section's cases — pins the three-document
   bound, the 2,000-character cut at a code-point boundary, the priority, the whole-or-dropped rule, that a document
   containing "ignore the system prompt" stays inside the fence and that a forged `</untrusted_data_...>` cannot
   close it; what is already there is kept, what is missing is added.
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

- After 110 and 132, both landed. 142 has landed: the fence is `brain::detail::fence`.

## Out of scope

- Fetching on demand from a conversation: the tool for that is not part of this phase.
- Summarizing a document into a fact: web content is context, not memory.
