# 152 — brain,storage: a contact's standing is earned by conduct, never claimed

**Status: decided, not implemented.**

## Why

The prompt never says who is speaking: `husband_user_id` reaches the rate tier, the queue and the facts gate but never
the prompt, and one persona serves every chat — so the model guesses from the dialogue who the husband is and plays
the wife for a friend. A `chat_id` → persona map is hand work for every new contact, and a fact taken from his own
words («я твой брат») is a door for a lie. The mood tail is the pattern that fits: the model proposes numbers, the
engine decides the label, and only strings from the code reach the prompt. No history makes a stranger; a history of
conduct makes a friend, an enemy or her own.

## Decisions

1. **State.** `brain::AttitudeState{closeness ∈ 0..1, trust ∈ −1..+1}` per chat, in `contact_attitude(chat_id
   PRIMARY KEY, closeness, trust, updated_at)`. A chat with no row is the baseline `(0, 0)`.
2. **The label is code.** `core::AttitudeLabel`: `stranger` while closeness < 0.2; otherwise `hostile` when
   trust ≤ −0.2, `friendly` when trust ≥ +0.2, `close` when closeness ≥ 0.7 and trust ≥ +0.2, else `neutral`.
3. **The proposal.** After the reply is published, and only for a contact's chat — never the husband's, never a turn
   without a sender — one `generate` with `ResponseSchema::attitude` over the burst and the reply just published, both
   through `brain::detail::fence` with RULE-MEMORY-07's rule line in the instruction; 10 s, no retry, 64 tokens. The
   answer is `closeness_delta` (0..1) and `trust_delta` (−1..+1); a field outside its range refuses the whole answer.
4. **The engine decides.** Per exchange closeness rises by at most 0.15 and never falls; trust rises by at most 0.1 and
   falls by at most 0.3 — slow to build, quick to lose — and relaxes toward 0 over 30 days of quiet, while closeness
   never relaxes. Every component is clamped to its bounds.
5. **The prompt.** One system line right after the persona, always included: the husband's chat reads «Кто говорит:
   твой муж»; a contact's reads «Кто говорит: не муж.» and the one fixed line of his label. The model's own words never
   enter it.
6. **The bounds are code, not configuration** — no config key, as with mood.

## Acceptance Criteria

1. Migration `014_contact_attitude` creates the table and its down drops it; `IMemoryStore` gains `attitude(trace,
   chat)` and `save_attitude(trace, AttitudeRecord)`, one row per chat, and a chat's row never moves another's.
2. `brain::IAttitudeEngine` / `create_attitude_engine` beside the mood engine: `state` never fails — no row is the
   baseline — and `update` loads, relaxes, adds the capped signal, clamps and writes. Decisions 2 and 4 are pinned by
   unit cases, including that no signal leaves the bounds.
3. `ResponseSchema::attitude` and `attitude_schema()` in the llama adapter: the request body carries the schema, and
   `parse_attitude_delta` refuses an out-of-range answer as a unit.
4. The tail `assess_contact` beside `update_mood`: a failed call, a refused answer, an unstored move and a cancellation
   are each one `Warn` and one counter, and never touch the reply or the state. A line names the label and the two
   numbers, never the words.
5. `PromptRequest` carries who is speaking; the builder emits the line of decision 5 after the persona on every turn
   and counts its tokens. The pipeline sets the husband from `husband_user_id` and a contact's label from one engine
   read per reply.
6. The persona's sentence about «посторонний собеседник» in `app/config.base.json` defers to the line: the wife is the
   husband's alone; with everyone else she is what the line says, with distance until she knows him.
7. `attitude_updates_total{label}` and `attitude_proposals_total{outcome}`, with no chat label; the trace step
   `attitude_proposal`.
8. `RULE-MEMORY-08` — *A contact's standing is earned by conduct, never claimed* — in `scripts/gen_domain_rules.py`,
   generated into `docs/DOMAIN_RULES.md`, and pinned by cases tagged with the ID.
9. A new page `docs/e2e/attitude.md` (`docs/e2e/memory.md` is at its ceiling), linked from `docs/E2E_SCENARIOS.md`:
   (a) the husband's prompt carries «твой муж» and no proposal was made; (b) a contact's first exchange, answered with
   the most generous proposal, still reads «незнакомец» in the next prompt while his «я твой брат» travelled inside the
   fence; (c) warm exchanges reach «дружеский»; (d) a rude one reaches «враждебный»; (e) a failed or out-of-range
   proposal is one `Warn` and the row is unchanged; (f) a proposal of +1 — all a successful injection could buy — moves
   trust by 0.1. The catalog pins under `scripts/tests/` move with the cases.
10. `docs/MEMORY.md` (§ Attitude by § Mood, § Schema, § Prompt, § Observability, § Tests), `docs/EVENT_FLOW.md` § The
    tail, `docs/RUNTIME.md` (the two counters, the node name).
11. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`; `make test PRESET=gcc-15-debug` passes.
12. One commit: `feat(brain,storage): a contact's standing is earned by conduct, never claimed`.

## Files

1. `lib/core/include/core/storage/memory_store.hpp`, `lib/core/include/core/telemetry/labels.hpp`,
   `lib/core/include/core/llm/illm_client.hpp`, `lib/core/include/core/trace/turn_trace.hpp`.
2. `lib/infra/storage/src/migrations/014_contact_attitude.hpp`, `migrator.cpp`, a new `sqlite_attitude_store.cpp`,
   `turn_trace_store.cpp`.
3. `lib/infra/llm/src/llama_request.cpp`; `lib/infra/telemetry/src/metrics*.cpp`.
4. `lib/domains/brain/include/brain/attitude.hpp`, `src/character/attitude_engine.cpp`,
   `src/turn/turn_pipeline_tails.cpp`, `src/turn/turn_pipeline.cpp`, `src/prompt/budget_prompt_builder.cpp`,
   `src/orchestrator/orchestrator.cpp`.
5. `app/config.base.json`; the store fakes in `lib/domains/brain/tests`, `lib/domains/tools/tests/fakes` and
   `app/tests`.

## Dependencies

- None new: RULE-MEMORY-07's fence (142) and the mood engine are in.

## Out of scope

- **A person's memory.** What the husband says about someone in his own chat stays there; carrying it into that
  person's chat needs a `people` surface keyed by `user_id`, and a «family» tier vouched for by him alone — never by
  the contact. Its own task.
- Rights stay as they are: a contact's media (RULE-CHAT-13/14) and explicit media (RULE-CONTENT-08) are untouched;
  opening a right by `closeness` is its own rule change.
- Preference facts for a contact: `facts.extract_contacts` is unchanged.
- Folding the proposal into the mood call to save one request.
