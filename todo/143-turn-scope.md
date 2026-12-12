# 143 — tools,brain,storage: a turn cannot act on another chat

**Status: decided, not implemented.**

## Why

The character's autonomy is bounded by target, not by permission. Every query is chat-scoped by contract
([RULE-ACCESS-09](../docs/DOMAIN_RULES.md)) and every owner command validates its target (task 115), but a
model-triggered tool needs the same determinism: whatever a conversation, a forwarded post or a fetched page tells her,
the turn may change only its own chat and peer, and it may never retrieve another chat's memories, facts or notes.
[RULE-MEMORY-05](../docs/DOMAIN_RULES.md) scopes recall by chat; no rule yet states the tool target scope.

## Acceptance Criteria

1. `core::ToolInvocation` carries the triggering chat, sender and peer; one shared pre-routing guard in `domains/tools`
   refuses an argument naming a chat or user outside that scope with the existing `INVALID_OPERATION` error result — no
   channel call, one `Warn`, and `tool_scope_refused_total{tool}` (the tool label is the bounded registry enum).
2. Read tools that accept ids keep refusing another chat at the channel seam; the tests supplement that contract rather
   than relocating it into each tool.
3. Retrieval isolation: a prompt assembled for chat A carries only A's recall frames, facts, notes and traces. A
   two-chat fake store test proves no B row reaches a search, a prompt or a tool result. Web documents are shared
   operator knowledge and are explicitly outside this rule.
4. No new capability is added: the three autonomous actions of the source brief (block the current peer, delete in the
   current chat, leave the current group) belong to the phases that own their commands; when exposed they take no
   arbitrary target and inherit the turn scope. The guard is verified with a test-registered fake state-changing tool.
5. `RULE-ACCESS-08` or the adjacent access rule in `scripts/gen_domain_rules.py` gains the turn-scope clause; its pinned
   cases stay green, one new case is tagged, and `docs/DOMAIN_RULES.md` is regenerated.
6. `lib/domains/tools/tests/` and `lib/domains/brain/tests/` pin: an out-of-scope target is refused before any channel
   call; an in-scope call proceeds; a two-chat store yields no cross-chat material; no text, user name or message id
   becomes a metric label.
7. `docs/EVENT_FLOW.md`, `docs/DOMAIN_RULES.md` and `docs/MEMORY.md` describe the scope.
8. `make test PRESET=gcc-15-debug` passes.
9. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
10. One commit: `feat(tools,brain,storage): a turn cannot act on another chat`, deleting this task file.

## Files

1. `lib/core/include/core/tools/executor.hpp` (the invocation scope), `lib/domains/tools/src/` (the guard and the
   registry validation), `lib/domains/tools/tests/`.
2. `lib/domains/brain/src/turn/turn_pipeline.cpp` (the peer and scope carried into the invocation),
   `lib/domains/brain/tests/`.
3. `lib/core/include/core/telemetry/itelemetry.hpp`, `lib/infra/telemetry/src/metrics.cpp` (the refusal counter).
4. `scripts/gen_domain_rules.py`, `docs/DOMAIN_RULES.md`, `docs/EVENT_FLOW.md`, `docs/MEMORY.md`.

## Dependencies

- After the Tools phase (091/137/093) and no later than the first model-facing state-changing tool; the
  Contacts/Messages/Groups phases (112–117) own the commands the guard protects.
- The isolation test reads the notes store behind `IMemoryStore` (tasks 128/129); this task does not edit their files.

## Out of scope

- The three autonomy tools themselves.
- A per-tool permission table or an owner role inside groups: the owner/contacts-only access model stays as it is.
- Cross-chat note search or a shared "global" memory.
