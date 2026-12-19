# 186 — shared: one UTF-8 code-point helper instead of thirteen copies

**Status: decided, not implemented.**

## Why

Every "bounded by N characters, not bytes" rule the docs state — Telegram's 4096, the reply's 1 000, a fact's 512,
a tool result's 8 KiB — rests on a private copy of the same three lines, in four layers. The copies differ today
only in casing and parameter names, but nothing keeps them equal, and the one deliberate variant is invisible:
`outbound_text.cpp:17` counts UTF-16 units because that is Telegram's real limit; `.clang-tidy:24-26` turns
`misc-include-cleaner` off, which is how these compile `<ranges>` without including it. Bare names below are unique
basenames.

- `code_points(std::string_view)` — `count_if(text, byte & 0xC0 != 0x80)` — has the same body 13 times:
  `lib/infra/llm/src/response_validator.cpp:48`, `lib/infra/web/src/html_text.cpp:133`,
  `lib/infra/comfy/src/workflow.cpp:293` (as `count_code_points`), `lib/infra/speech/src/wyoming_tts_client.cpp:53`,
  `lib/infra/storage/src/sqlite_note_store.cpp:49`, `lib/domains/tools/src/providers/tool_json.cpp:58`,
  `lib/domains/brain/src/turn/{turn_pipeline_recall.cpp:77,reply_chunks.cpp:34,turn_pipeline_tails.cpp:72}`,
  `lib/domains/brain/src/tools/tool_exposure.cpp:26`, `lib/domains/channel_tg/src/management/value_checks.hpp:49`.
- The same test is inlined in `app/src/wiring/web_ingest.cpp:30` and `outbound_text.cpp:14`, and "the first N code
  points" is the same loop five times (`tool_json.cpp:63-74`, `mcp_provider.cpp:61-71`, `html_text.cpp:386-393`,
  `budget_prompt_builder.cpp:62-70`, `llama_describer.cpp:99-110`).
- `is_continuation` is defined five times (`lib/domains/brain/src/turn/reply_chunks.cpp:29`, `turn_pipeline.cpp:51`,
  `lib/domains/brain/src/prompt/token_budget.cpp:16`, `lib/domains/tools/src/executor/tool_executor.cpp:47-49`,
  `llama_describer.cpp:82-84`) and the byte-capped cut `capped` beside the fourth (`tool_executor.cpp:53-59`).

## Acceptance Criteria

1. A new header-only module `lib/shared/utf8` (`include/utf8/utf8.hpp`, `tests/utf8_test.cpp`, a `CMakeLists.txt`
   through `aw_smlq_sfw__add_domain`, registered in the root `CMakeLists.txt` at `:119-121`) offers `code_points(text)`,
   `is_continuation(char)`, `first_code_points(text, n)` and `cut_bytes_at_code_point(text, max_bytes)`.
   `docs/MODULES.md:44-45` names `shared/` as the home of a dependency-free capability; every
   layer may link it.
2. The 13 definitions, the five predicates, the five "first N" loops, `advance_code_points` and `capped` include it;
   `truncate_at_code_point` keeps its public name (`llama_describer.hpp:58`) and becomes one call. `outbound_text.cpp`
   keeps its UTF-16 rule — its splitter takes `is_continuation`, and `utf16_units` is that rule as a count.
3. No behaviour change — every copy had the same body: `grep -rn 'std::size_t code_points(' app lib` finds one
   definition, under `lib/shared/utf8`; `grep -rn '& 0xC0\|& 0xc0' app lib --include=*.cpp --include=*.hpp`, read over
   `src/` only, names `lib/shared/utf8` and two decoders that read bytes instead of counting — the validator's scan in
   `lib/infra/web/src/html_text.cpp` (`:367`) and the typo pass's `decode` in
   `lib/domains/brain/src/character/reply_style.cpp` (`:132`) — and nothing else.
4. `utf8_test.cpp` asserts against literals: ASCII, Cyrillic, an emoji (4 bytes, 2 UTF-16 units), a truncated tail and a
   a cut before a continuation byte — each number cited from a sentence in the header's `@file` block. pass unchanged and are the oracle that no bound moved: `outbound_text_fuzz.cpp`,
   `test_reply_chunks.cpp`, `notes_store_test.cpp`, `test_executor.cpp`, `workflow_test.cpp`, `tts_test.cpp`.
6. `docs/MODULES.md` gains the `shared/utf8` row and its name in each consumer's `DEPS` column (the table mirrors the
   `CMakeLists.txt` lists); `aw_smlq_sfw__check_domain_graph` passes; `app/tests/tdlib_leak_probe.cpp` still builds.
7. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make test PRESET=gcc-15-debug`, and on Windows
   `make test PRESET=msvc-debug` (a new module, its `CMakeLists.txt`, the root list and the consumers' `DEPS`);
   `make fuzz` (Linux only — `outbound_text.cpp`, `token_budget.cpp`, `response_validator.cpp` and `workflow.cpp`
   are fuzz-driven).
8. One commit: `refactor(shared): one UTF-8 code-point helper instead of thirteen copies`, deleting this task file.

## Files

1. New `lib/shared/utf8/`: `CMakeLists.txt`, `include/utf8/utf8.hpp`, `tests/utf8_test.cpp`; the root `CMakeLists.txt`.
2. The `DEPS` of `lib/infra/{llm,web,comfy,speech,storage}`, `lib/domains/{brain,tools,channel_tg}` and `app`.
3. Every caller the Why names, under those modules' `src/` and `app/src/wiring/web_ingest.cpp`; `docs/MODULES.md`.

## Dependencies

- Before 191: `turn_pipeline.cpp:51-53` is one of the five predicates; land 186 first so it leaves there and 191 moves
  only the decoder (`turn_pipeline.cpp:55-81`).
- 180 edits `llama_describer.cpp` too (its request body), and 183, 161 and 190 edit `app/CMakeLists.txt`: any order,
  rebase whichever lands second.
- No `ponytail:` marker moves; no relation to #8/#10.

## Out of scope

- `core/` cannot link `shared/` (`docs/MODULES.md:51`): nothing moves into `core/`, and no copy is there.
- Decoders that read bytes rather than count them: `html_text.cpp`'s validator (`sequence_length` and its scan), the
  typo pass's `decode` and the recall gate's letter counter (`turn_pipeline.cpp:55-81`, which 191 moves).
- Telegram's 4096-unit rule: `outbound_text.cpp` changes how it tests a boundary, not what it enforces. A general
  Unicode library (normalisation, case folding, grapheme clusters).
