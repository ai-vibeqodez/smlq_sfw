# 155 — brain: pace a live reply by the chat quota so later pieces are not dropped

**Status: decided, not implemented.**

## Why

With `brain.live_reply` on (the default) the chunker releases a piece at every sentence end of 40 or more
characters and `send_pieces` offers the ready pieces one presence pause apart, 1.5–3 s. A local model streams a
2,000-character reply in a few seconds, so the pieces arrive at the pause cadence while the per-chat `sendMessage`
bucket holds a burst of 2 and refills one token every 3 s. With pauses of 1.5 s + u (u uniform in 0–1.5 s) the
bucket holds (u1+u2)/3 tokens after the third piece; the fourth needs (u1+u2+u3)/3 ≥ 1 — one draw in six — and when
it is refused the fifth almost always passes: a five-piece reply goes out as 1, 2, 3, 5, and past the third piece
roughly every other piece is dropped (`tg_channel_voice.cpp:81` spends a token the same way before a text reply).

The husband reads a reply with sentences missing from the middle; the only trace is the channel's `Warn` and
`tg_messages_sent_total{status="dropped"}` — Brain's line says `pieces=5 status=ok`. The documented ceiling is binding
today: the feature that "needs more" is live reply, on by default. The decisive evidence:

- `lib/domains/brain/src/turn/turn_pipeline_reply.cpp:246-264` — `send_pieces` sleeps `delay_policy_->pick()` before
  every piece after the first, publishes fire-and-forget and counts `reply_chunk(ok)`; `:225` logs `reply delivered`.
- `lib/domains/brain/include/brain/echo_delay.hpp:31-32` — `NaturalEchoDelay` 1,500–3,000 ms;
  `app/config.base.json:118-121` — `message_rate` burst 2, refill 1/3 per s.
- `lib/domains/channel_tg/src/limits/outbound_limiter.cpp:55-64` — every `sendMessage` draws on its chat's bucket
  first; `lib/domains/channel_tg/src/channel/tg_channel_traffic.cpp:137-142` — a refusal logs, counts `dropped` and
  returns false; nothing is queued (`tg_channel_impl.hpp:99-103`, the marker; RULE-RATE-03, `docs/DOMAIN_RULES.md:76`).
- `docs/e2e/live-reply.md:16` (E2E-LIVE-01) uses "a sleeper that never suspends", and the channel tests send parts
  back to back (`docs/e2e/rate.md:68-79`, E2E-RATE-05): no test runs a live reply through the limiter on a clock.

## Acceptance Criteria

1. A live reply of five pieces is delivered whole under the default `telegram.message_rate`, by one of two
   implementations: (a) Brain — `telegram.message_rate` reaches `TurnPipeline` through `create_orchestrator`, and the
   pause before every piece after the first is `std::max(delay_policy_->pick(), refill period + 250 ms)` in
   `send_pieces`; or (b) channel_tg — one refused part per chat is kept with its `Refusal.wait`, retried from
   `receive_one()` (`tg_channel_loop.cpp:119`) once elapsed, and dropped in `stop()` and `~TgChannel`.
2. Under (a) a brain test asserts that a five-piece live reply asks the sleeper for at least the refill period before
   every piece after the first, and E2E-LIVE-01's 1,500 ms assertion (`docs/e2e/live-reply.md:20`) moves with it.
   Under (b) a channel_tg test on the FakeClock publishes five `SendMessageCommand` for one chat 1.5 s apart, and all
   five reach the fake client with `sent()` holding no `dropped` (today the fourth is dropped).
3. Either way a graph run under `app/tests/` drives a five-piece live reply through the production pipeline and the
   production `channel_tg` over the fake `ITdClient` on a FakeClock: the fake client's log holds five `sendMessage`
   and no `sendMessage dropped` line is written.
4. `docs/e2e/live-reply.md` gains "a five-piece reply is delivered whole at the default quota"; with (b), E2E-RATE-05
   and the RULE-RATE-03 row move in the same commit and `docs/DEBT.md` is regenerated without the marker.
5. `docs/EVENT_FLOW.md` § *A reply sent while it is written* states the pacing rule.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`. Under (b) also `make asan && make tsan` (Linux
   only; the pending part is written on the bus pool and retried on the receive thread) and `make rules-check` (the
   rule row changes `scripts/gen_domain_rules.py`).
7. One commit: `fix(brain): pace a live reply by the chat quota so later pieces are not dropped`, deleting this task
   file. Under (b) the RULE-RATE-03 row, the regenerated `docs/DOMAIN_RULES.md`, its tagged case and the regenerated
   `docs/DEBT.md` land in that same commit (DOMAIN_RULE_CHANGE step 4).

## Files

1. (a) `lib/domains/brain/src/turn/turn_pipeline_reply.cpp`, `lib/domains/brain/include/brain/turn_pipeline.hpp`
   (the refill period), `lib/domains/brain/src/orchestrator/orchestrator.cpp` and `app/src/wiring/graph.cpp`
   (`create_orchestrator` takes `telegram.message_rate`).
2. (b) `lib/domains/channel_tg/src/channel/tg_channel_impl.hpp`, `tg_channel_traffic.cpp`, `tg_channel_loop.cpp`,
   `tg_channel.cpp` (same directory); `scripts/gen_domain_rules.py` (the RULE-RATE-03 row), `docs/DOMAIN_RULES.md`,
   `docs/DEBT.md`.
3. Tests `lib/domains/brain/tests/test_live_reply.cpp`, `lib/domains/channel_tg/tests/test_ratelimit.cpp` (b), a
   graph run under `app/tests/e2e/`; docs `docs/e2e/live-reply.md`, `docs/e2e/rate.md` (b), `docs/EVENT_FLOW.md`.

## Dependencies

- Independent of 154 (the PostgreSQL cutover): no store is touched.
- Adjacent to 191 (brain: move reads out of `TurnPipeline::run`) and 175 (app: lane start barrier off the embedding
  call): this task edits `send_pieces` in `turn_pipeline_reply.cpp` — any order, rebase whichever lands second.
- Under (b) the task pays the DEBT marker at `lib/domains/channel_tg/src/channel/tg_channel_impl.hpp:103` and
  changes RULE-RATE-03 (named above); 166 enforces both later. Nothing under ai-warevo/.github.

## Out of scope

- Raising `telegram.message_rate` by configuration: the next piece count outruns any burst.
- Under (a), the splitter's back-to-back parts (E2E-RATE-05's third part): RULE-RATE-03 keeps its drop and the
  `tg_channel_impl.hpp:103` marker stays.
- Retrying or editing a piece after the fact (RULE-CONTENT-09), and teaching `send_pieces` the channel's refusal —
  the bus is one-way and no answer is added.
- `record_audio`'s own late publication (156).
