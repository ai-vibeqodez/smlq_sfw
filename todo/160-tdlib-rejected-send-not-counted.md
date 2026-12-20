# 160 — channel_tg: count a sendMessage TDLib refuses in tg_messages_sent_total

**Status: decided, not implemented.**

## Why

Three outbound paths count a message the channel did not deliver: the limiter's drop, the missing client, and the
later `updateMessageSendFailed`. A `sendMessage` TDLib refuses outright — `403 CHAT_WRITE_FORBIDDEN`,
`400 PEER_ID_INVALID`, a `429` on the send — is not one of them: `handle_request_error` logs one `Error` line and
moves no counter. The turn is already over by then (`brain: reply delivered … status=ok` was written before the
send), so `tg_messages_sent_total{status="error"}` stays flat and nothing else in the metric set records that this
reply never left the process. A dashboard alerting on the `error` series never fires for the commonest refusals,
while the error contract says an outbound refusal of a message is counted. The decisive evidence:

- `lib/domains/channel_tg/src/channel/tg_channel_responses.cpp:20-37` — a TDLib `error` answer to a fire-and-forget
  request goes to `handle_request_error` (`:61-96`): one `Error` line (`:92-94`), a retry only for `contacts`, and
  no `telemetry_->message_sent(...)` on any path, the 429 included (`:29`, `:51-59`).
- `lib/domains/channel_tg/src/channel/tg_channel_traffic.cpp:139-141`, `:168-171` and `:249-254` — the three paths
  that do count.
- `docs/EVENT_FLOW.md:331-333` — every outbound refusal is one line and is "counted in
  `tg_messages_sent_total{status="dropped"}` where a message is what was dropped"; `docs/RUNTIME.md:186` —
  `{status="ok|error|dropped"}`.
- `lib/domains/channel_tg/tests/test_outbound_photo.cpp:282-283` pins the gap: "A request TDLib refused is logged,
  as a refused text send is: no outcome ever follows it, so no count." `CHECK(f.telemetry->sent().empty())`;
  `test_outbound_voice.cpp:276-282` the same; the text cases (`test_outbound.cpp:268-284`) assert only the log line.

## Acceptance Criteria

1. `handle_request_error` counts a message request TDLib refused: after the line,
   `if (is_message_request(request->kind)) telemetry_->message_sent(core::SendStatus::error);`. A 429 keeps its
   `flood_wait_total` and counts `error` too — or `dropped`, if the limiter's word is preferred — and the choice is
   written down in the pages of criterion 4.
2. `test_outbound.cpp` "a rejected sendMessage is logged with its trace, chat and code" asserts
   `sent() == {SendStatus::error}` in its 403 and 429 sections; `test_outbound_photo.cpp:282-283` and the voice
   counterpart (`test_outbound_voice.cpp:276-282`) assert the same.
3. `docs/e2e/rate.md` carries the case: a refused send is counted.
4. `docs/EVENT_FLOW.md` § *The error contract* and `docs/RUNTIME.md` § *Health endpoint* state which refusals count
   and under which status.
5. `make rules-check` passes: the three cases stay the pins of RULE-CONTENT-06 and RULE-RATE-06, and no `RULE-*` row
   changes — both rules state the log line, not the counter.
6. `make local-gate PRESET=clang-22-libcxx-debug` → `GATE PASSED`.
7. One commit: `fix(channel_tg): count a sendMessage TDLib refuses in tg_messages_sent_total`, deleting this task
   file.

## Files

1. `lib/domains/channel_tg/src/channel/tg_channel_responses.cpp`.
2. Tests: `lib/domains/channel_tg/tests/test_outbound.cpp`, `test_outbound_photo.cpp`, `test_outbound_voice.cpp`.
3. `docs/e2e/rate.md`, `docs/EVENT_FLOW.md`, `docs/RUNTIME.md`.

## Dependencies

- Before 185 (telemetry: metric table), which reorganises how metrics are defined: the new outcome of
  `tg_messages_sent_total` lands first, so the table records it once.
- Independent of 154 (the PostgreSQL cutover); pays no DEBT marker; nothing under ai-warevo/.github. 166 (ci:
  rules-check + debt-check on every PR) enforces the pins later and changes nothing here.

## Out of scope

- Documenting the omission instead ("the `error` series counts outcome updates only"): the task decides the refusal
  is counted.
- Retrying a refused send or telling the turn: the bus is one-way and a dropped reply is not re-sent
  (RULE-CONTENT-06).
- Counting a refused query (`channel_query_fail`, answered to its coroutine) or a refused management operation (its
  own `management_ops_total` family).
- The telemetry table itself (185).
