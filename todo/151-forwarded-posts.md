# 151 — channel_tg,storage,brain: a forwarded post is marked, so its words are framed

**Status: decided, not implemented.**

## Why

Task 142 fenced every untrusted block the prompt builder emits and found a forwarded post is not one of them yet: the
channel filter admits a forwarded text post as an ordinary typed message — TDLib's `forward_info_` is never read — so
neither `IncomingMessage` nor `MemoryMessage` can mark one, and the builder renders third-party text as the husband's
own, outside the fence. Task 142's criterion 1 named forwarded-message text; this task supplies the input it lacked.

## Acceptance Criteria

1. `core::channel::IncomingMessage` gains `forwarded`, which `channel_tg` sets from TDLib's `forward_info_` of an
   accepted `messageText`; the memory writer stores the row as `core::MessageKind::forwarded`, and the History import
   maps an exported message with `forwarded_from` to the same kind.
2. `SqliteMemoryStore` spells the kind `forwarded` in `kind_text` / `parse_kind` — the column is TEXT, so there is no
   migration — and `docs/MEMORY.md` § Schema lists the spelling.
3. `brain::BudgetPromptBuilder` renders an incoming `forwarded` row — in the window, in the excerpt section and as the
   turn's own message — through `brain::detail::fence` (RULE-MEMORY-07), behind a `[forwarded] ` provenance line.
4. The channel's scenario in `docs/e2e/inbound-filter.md` gains the case of a forwarded post published with the mark,
   and `docs/e2e/media.md` or `docs/e2e/memory.md` the case of its words reaching the model inside the frame.
5. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make test PRESET=gcc-15-debug` passes.
6. One commit: `feat(channel_tg,storage,brain): a forwarded post is marked, so its words are framed`.

## Files

1. `lib/core/include/core/channel/message.hpp`, `lib/core/include/core/storage/memory_store.hpp`.
2. `lib/domains/channel_tg/src/channel/tg_channel_traffic.cpp` and its filter tests.
3. `lib/infra/storage/src/sqlite_memory_store.cpp`, `app/src/wiring/memory_writer.cpp`, the History import.
4. `lib/domains/brain/src/prompt/budget_prompt_builder.cpp`, `lib/domains/brain/tests/test_prompt_fence.cpp`.

## Dependencies

- After 142 (the fence, RULE-MEMORY-07).

## Out of scope

- The deferred queue's row, which a deferred burst stores as text alone: the `ponytail:` in `turn_pipeline.cpp` names
  the kind it lacks, and the morning turn's prompt follows it.
- Forwarding on command (`forwardMessages`): that is the Messages phase's operation, not an inbound mark.
