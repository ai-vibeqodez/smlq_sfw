# Rate

The four token buckets — `telegram.contact_rate`, `telegram.husband_rate`, `telegram.message_rate`,
`telegram.outbound_rate` — the flood pause, and what each refusal costs. Every case drives a bucket on the injected
steady clock (`steady_clock_fn`): the runner advances the clock, it never sleeps. A limiter drop is never silent — one
`Warn` naming the gate that refused, with the trace, the chat and `error_code=103 (channel_rate_limit)`. Quoted drop
lines keep the doc's placeholders: `{t}` is the message's trace, `{ms}` and `N` the reported milliseconds.

**Sources:** [DOMAIN_RULES § Rate](../DOMAIN_RULES.md#rate--how-much), [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [CONFIGURATION § Keys](../CONFIGURATION.md#keys), [E2E_SCENARIOS](../E2E_SCENARIOS.md).

### E2E-RATE-01 — a contact's fourth message is dropped, and the next token answers it
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-01](../DOMAIN_RULES.md#rate--how-much),
  [RULE-RATE-07](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.husband_user_id=10`; `telegram.contact_rate.burst=3`, `telegram.contact_rate.refill_per_sec=1/3`;
  the outbound buckets left above what this draws — `telegram.message_rate.burst=10`,
  `telegram.outbound_rate.burst=100`; `EchoHandler` is the only handler; contacts 7 and 8 admitted; clock starts at `t0`.
- **Action:** contact 7 sends ids 101–103 and id 104 at `t0`, contact 8 sends id 201 at `t0`, and id 104 is delivered
  again to the run at `t0+3s`.
- **Assert:**
  - log: no `Warn` line `rate limit — dropped message sender_uid=7 cooldown={ms}ms` before the one for id 104
  - log: exactly one `Warn` line `rate limit — dropped message sender_uid=7 cooldown={ms}ms`, carrying that message's
    trace, its chat and `error_code=103 (channel_rate_limit)`
  - log: no `Warn` line `rate limit — dropped message sender_uid=8 cooldown={ms}ms` — a sender spends no other's tokens
  - reply: chat 7 receives one message before `t0+3s` and a second one after the redelivered id 104 — the bucket
    refilled its first token in 3 s, and a limiter drop never entered the dedup cache
  - action: the fake `ITdClient` request log holds `viewMessages` for chat 7 three times at `t0` and a fourth after the
    redelivery, and nothing at all for the first delivery of id 104

### E2E-RATE-02 — the husband's tier is 20/2 and still bounded
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-01](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** the defaults stand — `telegram.husband_rate.burst=20`, `telegram.husband_rate.refill_per_sec=2`,
  `telegram.contact_rate.burst=3`; `telegram.outbound_rate.burst=200`, `telegram.message_rate.burst=200`;
  `EchoHandler` only; the husband (user 10) and contact 7 admitted; clock starts at `t0`.
- **Action:** the husband sends ids 501–521 in his chat at `t0`, and contact 7 sends ids 601–603 in his own at `t0`.
- **Assert:**
  - log: no `Warn` line `rate limit — dropped message sender_uid=10 cooldown={ms}ms` among ids 501–520
  - log: exactly one `Warn` line `rate limit — dropped message sender_uid=10 cooldown={ms}ms`, for id 521
  - log: no `Warn` line `rate limit — dropped message sender_uid=7 cooldown={ms}ms` — the husband's burst spent
    nothing of the contact's bucket, still full at its own tier of 3
  - reply: one message in the husband's chat and one in contact 7's

### E2E-RATE-03 — the sender buckets follow the allowlist, and only the husband is pinned
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-01](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.contact_rate.burst=3`, `telegram.contact_rate.refill_per_sec=1/3`, and the default husband tier
  of 20/2; `telegram.outbound_rate.burst=200`, `telegram.message_rate.burst=200`; `EchoHandler` only; the husband
  (user 10) and contact 7 admitted; clock starts at `t0`.
- **Action:** at `t0` contact 7 sends ids 101–104 and the husband sends ids 501–523; at `t0+1s` the fake client answers
  `updateUser` with `is_contact=false` for 7 and then with `is_contact=true`; at `t0+2s` contact 7 sends ids 301–304 and
  the husband sends ids 524–530.
- **Assert:**
  - log: exactly two `Warn` lines `rate limit — dropped message sender_uid=7 cooldown={ms}ms`, one per pass — the
    re-added contact started over at the full burst of 3, not at the 0.67 tokens the clock had refilled
  - log: exactly six `Warn` lines `rate limit — dropped message sender_uid=10 cooldown={ms}ms`, three per pass — the
    husband's bucket was never dropped with the allowlist, so ids 524–530 found only the 4 tokens 2/s refilled

### E2E-RATE-04 — a throttled message has no side effect at all
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-02](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.contact_rate.burst=1`, `telegram.contact_rate.refill_per_sec=1/3`;
  `telegram.outbound_rate.burst=100`, `telegram.message_rate.burst=100`; `EchoHandler` only; contact 7 admitted; the
  store's writer is off, so the stored window is empty and the turn has no recall rewrite; clock starts at `t0`.
- **Action:** contact 7 sends id 700 at `t0` — the bucket's last token — and id 701 at `t0`.
- **Assert:**
  - log: one `Warn` line `rate limit — dropped message sender_uid=7 cooldown={ms}ms` for id 701
  - action: the fake `ITdClient` request log holds no `viewMessages` naming id 701 — no read receipt
  - action: the same log holds one `setChatTyping` and one `sendMessage`, both id 700's turn
  - trace: no step is journalled under id 701's `trace_id` — no bus event, so no turn and no reply

### E2E-RATE-05 — a third part in one chat is dropped at the chat quota
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-03](../DOMAIN_RULES.md#rate--how-much),
  [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** the per-chat defaults stand — `telegram.message_rate.burst=2`, `telegram.message_rate.refill_per_sec=1/3`;
  `telegram.outbound_rate.burst=100`; `TgChannel` started with no handler, the fake `ITdClient` answering every request
  with success; clock starts at `t0`.
- **Action:** the run publishes `SendMessageCommand{chat_id=7, text="a"}` three times at `t0`.
- **Assert:**
  - action: the fake client's request log holds two `sendMessage` for chat 7
  - log: one `Warn` line `sendMessage dropped trace_id={t} chat_id=7 error_code=103 (channel_rate_limit) — chat quota (Nms left)`
  - metrics: `tg_messages_sent_total{status="dropped"}` += 1
  - metrics: `tg_messages_sent_total{status="ok"}` += 2

### E2E-RATE-06 — the process-wide ceiling drops the throttled request past its burst
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-04](../DOMAIN_RULES.md#rate--how-much),
  [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `telegram.outbound_rate.burst=2`, `telegram.outbound_rate.refill_per_sec=1/3`;
  `telegram.message_rate.burst=100`; `TgChannel` started with no handler, the fake `ITdClient` answering with success;
  clock starts at `t0`.
- **Action:** at `t0` the run publishes `SendMessageCommand{chat_id=7, text="a"}`, then
  `SendTypingCommand{chat_id=7}`, then `SendMessageCommand{chat_id=8, text="a"}`, and at `t0+3s`
  `SendTypingCommand{chat_id=8}`.
- **Assert:**
  - action: the fake client's request log holds one `sendMessage` (chat 7) and one `setChatTyping` at `t0`, and no
    `sendMessage` for chat 8
  - log: one `Warn` line naming `error_code=103 (channel_rate_limit)` and the gate `— global ceiling (Nms left)`
  - action: the `setChatTyping` of `t0+3s` reached TDLib — the ceiling refills one token every 3 s
  - metrics: `tg_messages_sent_total{status="dropped"}` += 1

### E2E-RATE-07 — the flood pause refuses first, costs no token, and is only ever extended
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-05](../DOMAIN_RULES.md#rate--how-much),
  [RULE-RATE-06](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.outbound_rate.burst=3`, `telegram.outbound_rate.refill_per_sec=0.01`;
  `telegram.message_rate.burst=100`; `TgChannel` started with no handler; the fake `ITdClient` answers the first
  `sendMessage` with a `Too Many Requests` error carrying `retry after 30` and the second with the same error carrying
  `retry after 5`, and every later request with success; clock starts at `t0`.
- **Action:** at `t0` publish `SendMessageCommand{chat_id=7, text="a"}` and `SendMessageCommand{chat_id=8, text="a"}`;
  at `t0+10s` `SendMessageCommand{chat_id=9, text="a"}` and `SendTypingCommand{chat_id=9}`; at `t0+30s`
  `SendMessageCommand{chat_id=11, text="a"}` and `SendMessageCommand{chat_id=12, text="a"}`.
- **Assert:**
  - action: the fake client's request log holds the two sends of `t0`, nothing at `t0+10s` — the `retry after 5` answer
    never lifted the longer wait, so the pause was still in force at `t0+10s`
  - action: chats 9 and 10 appear in no later request — a request refused during the pause is never retried
  - log: two `Warn` lines naming the gate `flood-wait cooldown` under `error_code=103 (channel_rate_limit)`
  - log: one `Warn` line naming the gate `— global ceiling (Nms left)`, for chat 12 at `t0+30s` — one ceiling token
    was left, so the refusals inside the pause drew nothing
  - metrics: `tg_messages_sent_total{status="ok"}` += 1 — only chat 11's send went out

### E2E-RATE-08 — a chat over its own quota spares the shared bucket
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-05](../DOMAIN_RULES.md#rate--how-much),
  [RULE-RATE-03](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.outbound_rate.burst=2`, `telegram.outbound_rate.refill_per_sec=1/3`;
  `telegram.message_rate.burst=1`, `telegram.message_rate.refill_per_sec=1/3`; `TgChannel` started with no handler, the
  fake `ITdClient` answering with success; clock starts at `t0`.
- **Action:** at `t0` the run publishes `SendMessageCommand{chat_id=7, text="a"}`,
  `SendMessageCommand{chat_id=7, text="b"}` and `SendTypingCommand{chat_id=7}`.
- **Assert:**
  - log: one `Warn` line `sendMessage dropped trace_id={t} chat_id=7 error_code=103 (channel_rate_limit) — chat quota (Nms left)`
  - log: no `Warn` line naming the gate `— global ceiling (Nms left)` — the refused part cost the shared bucket nothing
  - action: the fake client's request log holds the `setChatTyping` for chat 7: the ceiling's second token was still
    there when it was asked

### E2E-RATE-09 — a 429 with no number means 30 s, and one past an hour is capped
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-06](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.outbound_rate.burst=100`, `telegram.message_rate.burst=100`; `TgChannel` started with no
  handler; the fake `ITdClient` answers the first `sendMessage` with a `Too Many Requests` error whose message carries
  no number, the second with a `Too Many Requests` error carrying `retry after 7200`, and everything else with success;
  clock starts at `t0`.
- **Action:** at `t0` publish `SendMessageCommand{chat_id=7, text="a"}`; at `t0+29s` and again at `t0+30s`
  `SendTypingCommand{chat_id=7}`; at `t0+31s` `SendMessageCommand{chat_id=8, text="a"}`; at `t0+3630s` and at
  `t0+3631s` `SendTypingCommand{chat_id=8}`.
- **Assert:**
  - action: the fake client's request log holds no request at `t0+29s` and the `setChatTyping` of `t0+30s` — a missing
    number is the 30 s default
  - action: it holds the `setChatTyping` of `t0+3631s` and not the one of `t0+3630s` — the `retry after 7200` answer
    was capped at one hour, not the two hours Telegram asked for
  - log: one `Warn` line naming the gate `flood-wait cooldown` under `error_code=103 (channel_rate_limit)`, for the
    typing refused at `t0+29s`
  - log: two `Warn` lines naming `flood-wait on sendMessage`, one per 429 answer, the second saying the wait was capped, as `OutboundLimiter::kMaxFloodWait`
    reports it when Telegram asked for more

### E2E-RATE-10 — the bucket maps hold 1,024 rows, and a forgotten chat starts over full
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-RATE-07](../DOMAIN_RULES.md#rate--how-much)
- **Setup:** `telegram.message_rate.burst=1`, `telegram.message_rate.refill_per_sec=1/3`;
  `telegram.outbound_rate.burst=4096`; `TgChannel` started with no handler, the fake `ITdClient` answering with
  success; clock starts at `t0`.
- **Action:** at `t0` the run publishes `SendMessageCommand{chat_id=C, text="a"}` for `C` = 1, then 2…1025 in order,
  then chat 1 again, and at `t0+1s` chat 1 once more.
- **Assert:**
  - action: the fake client's request log holds two `sendMessage` for chat 1 — its quota was rebuilt, because the
    1,025th chat row forgot the first, and a forgotten chat starts over with a full bucket
  - log: one `Warn` line `sendMessage dropped trace_id={t} chat_id=1 error_code=103 (channel_rate_limit) — chat quota (Nms left)`
    for the request of `t0+1s` — the rebuilt bucket held exactly the configured burst of 1
  - log: no `Warn` line naming the gate `— global ceiling (Nms left)` — the ceiling never refused anything here

### E2E-RATE-11 — a sendMessage TDLib refuses is counted
- **Tag:** [auto-e2e] · drive=graph · source:
  [RULE-CONTENT-06](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [RULE-RATE-06](../DOMAIN_RULES.md#rate--how-much), [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `telegram.outbound_rate.burst=100`, `telegram.message_rate.burst=100`; `TgChannel` started with no handler;
  the fake `ITdClient` answers the first `sendMessage` `403 CHAT_WRITE_FORBIDDEN`, the second with a provisional message
  and then `updateMessageSendSucceeded`, the third with `Too Many Requests: retry after 5`; clock starts at `t0`.
- **Action:** at `t0` the run publishes `SendMessageCommand{chat_id=7, text="a"}` three times.
- **Assert:**
  - action: the request log holds three `sendMessage` for chat 7 — nothing is retried
  - log: two `Error` lines `sendMessage rejected trace_id={t} chat_id=7`, the first under
    `error_code=104 (channel_send_fail)` naming `tdlib code 403 CHAT_WRITE_FORBIDDEN`, the second under
    `error_code=103 (channel_rate_limit)` naming `tdlib code 429`, and one `Warn` line `flood-wait on sendMessage`
  - metrics: `tg_messages_sent_total{status="error"}` += 2 — one per refused send, the 429 included
  - metrics: `tg_messages_sent_total{status="ok"}` += 1
  - metrics: `flood_wait_total` += 1

## Drive note

Every case here is `drive=graph`, because a 429, a flood wait and a read receipt are each expressed through the fake
`ITdClient`'s scripted answers. What no seam can script — Telegram throttling a live session on its own, or the read
state as the other side sees it — is a `[manual-live]` case with `drive=telegram-live` and its seam named in
**Auto-blocked:**; no rule of this section needs one.
