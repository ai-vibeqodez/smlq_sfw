# 191 — brain: move the reads and prompt-record log out of TurnPipeline::run

**Status: decided, not implemented.**

## Why

`run` is what the docs call "the one turn pipeline, where every stage of a reply lives"
(`docs/DOMAIN_BOUNDARIES.md:53-54`); at 358 lines it is read by scrolling, and the three inline reads repeat one
shape — await the store, on failure one `Warn` naming the trace, the chat and the code, answer with the empty
section — that `turn_pipeline_recall.cpp` already factors for recall. Two lines of headroom mean the next stage (a
new prompt section, a new gate) starts with a mechanical split.

- `lib/domains/brain/src/turn/turn_pipeline.cpp` is 498 lines against the 500-line ceiling
  (`docs/CODING_CONVENTIONS.md:134`); `TurnPipeline::run` spans `:139-496`, one coroutine of 358 lines.
- The file's `@file` block (`:1-6`) lists the stages already moved out (`turn_pipeline_reply.cpp`,
  `turn_pipeline_recall.cpp`, `turn_pipeline_tails.cpp`), but four kinds are still inline: the Hearing and Seeing stage
  calls (`:176-191`, `:200-213`), the web-context read (`:355-378`), the facts read (`:382-389`) and 32 lines of
  prompt-record logging (`:433-464`) that mirror `PromptRecord` field by field.
- The anonymous namespace (`:33-130`) also carries a UTF-8 predicate (`:51-53`, one of 186's copies) and a code-point
  decoder (`:55-81`).

## Acceptance Criteria

1. `turn/turn_pipeline_reads.cpp`: `read_history`, `read_web_context` and `read_facts` members, each returning its
   section and logging its own fallback — moves `turn_pipeline.cpp:268-283` and `:355-389`.
2. The Hearing and Seeing stage calls move into their existing per-stage units, `turn/turn_pipeline_hearing.cpp` and
   `turn/turn_pipeline_seeing.cpp`, as one member each parameterised by the client asked, the kind published and
   whether the text replaces the burst's — moves `:176-213`.
3. `log_prompt_record(const PromptRecord&)` under `prompt/`, beside `PromptRecord`
   (`lib/domains/brain/include/brain/prompt_builder.hpp:147`), moving `:433-464` unchanged.
4. No behaviour change: `run` keeps the order of the stages and the cancellation checks between them — every `co_await`
   stays in the same sequence relative to the checks at `:257,318,350`.
5. `turn_pipeline.cpp` is under 350 lines and `run` under 250; `make lines-check` passes with the new file under 500.
6. `lib/domains/brain/tests/test_llm.cpp`, `test_facts.cpp`, `test_prompt_web.cpp`, `test_orchestrator.cpp` and the
   pipeline cases pass unchanged: they pin the stage order (the store's failed-read `Warn` lines, the fixed sentence
   `не расслышала, повтори?`, the media events published before the prompt) and the `RULE-BRAIN-*` catalogue
   (`make rules-check`).
7. The `brain_src_ladder` target passes (the new file is in `turn/`, the log in `prompt/`, both existing layers in
   order); `make docs-check` passes.
8. The `ponytail:` markers at `turn_pipeline.cpp:223` and `:323` move with their lines, and
   `lib/domains/brain/include/brain/turn_pipeline.hpp:319` moves if the new declarations land above it; `docs/DEBT.md`
   is regenerated in the same commit so `make debt-check` passes.
9. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make asan && make tsan` (Linux only — work moves
   inside the turn pipeline's coroutine, so its frame changes); `make test PRESET=gcc-15-debug`, and on Windows
   `make test PRESET=msvc-debug` (`lib/domains/brain/CMakeLists.txt` lists its sources, `:2-33`, and gains one).
10. One commit: `refactor(brain): move the reads and prompt-record log out of TurnPipeline::run`, deleting this task
    file.

## Files

1. `lib/domains/brain/src/turn/turn_pipeline.cpp`; new `turn_pipeline_reads.cpp`; the existing
   `turn_pipeline_hearing.cpp` and `turn_pipeline_seeing.cpp`.
2. `lib/domains/brain/src/prompt/`: the `log_prompt_record` pair; `lib/domains/brain/include/brain/turn_pipeline.hpp`
   (the member declarations; the marker at `:319`); `lib/domains/brain/CMakeLists.txt`.
3. `docs/DEBT.md` (regenerated).

## Dependencies

- After 186: `turn_pipeline.cpp:51-53` is one of its five predicates; land 186 first so the predicate leaves there and
  this task moves only the decoder.
- 155 also adds a member to `turn_pipeline.hpp` and edits `turn_pipeline_reply.cpp`: any order, and whichever lands
  second regenerates `docs/DEBT.md` for the `:319` row. 175 touches no brain file.
- `docs/DEBT.md`: the rows for `turn_pipeline.cpp:223`, `:323` and `turn_pipeline.hpp:319`.

## Out of scope

- Retiming anything: a stage, a cancellation check or a `Warn` moves, none is reordered or reworded.
- The recall stage (`turn_pipeline_recall.cpp`) and the three tails (`turn_pipeline_tails.cpp`): already factored, and
  the twin tails' bodies are not merged.
- `budget_prompt_builder.cpp` (490 lines), `TgChannel`'s header (500 lines), the periodic-loop coroutines in
  `app/src/wiring/` and `scripts/`: seen and not filed. A UTF-8 helper of brain's own: the decoder moves, it is not
  generalised (186 owns the shared one).
