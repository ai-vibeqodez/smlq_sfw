# Model reply

Twelve cases pin the model client as the running bot shows it: the reply body, every marker row of the double's table with
its counter, its journal word and its attempt count, the two schema tails, the embedding call, and the content rules that
decide what leaves the chat. Every reply here is one message, so the nine that drive a reply run with
`brain.live_reply=false` — the call a turn with a tool to call and a turn with nothing to answer are asked with; the
streamed reply is [Live reply](live-reply.md). Marker cases are `drive=process` — the installed binary beside the double, so an attempt
count is read from the double's own log; a case whose signals are only the outbound command or the journal is `drive=graph`.

**Sources:** [LLM](../LLM.md), [LOCAL § Test double](../LOCAL.md#test-double-for-http-services),
[RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [DOMAIN_RULES § Content](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[EVENT_FLOW § A message, end to end](../EVENT_FLOW.md#a-message-end-to-end), [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
[MEMORY § Schema](../MEMORY.md#schema) for the tables a `db:` line may name.

### E2E-LLM-01 — A markerless message: one plain-text reply POST, the body it carries, the ok counter
- **Tag:** [auto-e2e] · drive=process · source: [LLM § The reply contract](../LLM.md#the-reply-contract),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services), [RULE-CONTENT](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); fresh `storage.path`
  DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`; `logging.level=DEBUG`; the markerless mapping
  `chat-completions-success.json` (the *(none)* row: `200`, `finish_reason: "stop"`, a plain-text `message.content`)
- **Action:** the husband sends a text message carrying no `LLM_TEST_` marker
- **Assert:**
  - reply: one outbound message, its text the double's plain `message.content`
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows one reply attempt for that turn — the markerless row, no retry
  - action: that POST carries `model` `gemma-3-12b-it-abliterated.q4_k_m.gguf`, `temperature 0.7`, `top_p 0.9`, `max_tokens 1024`
  - action: no reply POST carries `response_format` — only the two schema tails do; the reply carries the live tool catalog
  - metrics: `llm_requests_total{status="ok"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `query_rewrite` step and one `model_turn` step, both `status='ok'`
  - log: one `llm: completion ok` at `Debug` and one `brain: llm reply` at `Info`

### E2E-LLM-02 — LLM_TEST_UNAVAILABLE: a connection reset, both retries, then the fallback
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](../LLM.md#deadlines-and-retries),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `brain.typos_enabled=false`; the double answers `connection reset` (`chat-completions-unavailable.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_UNAVAILABLE`
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows three attempts of the reply completion (a connect failure answers with both retries)
  - metrics: `llm_requests_total{status="unavailable"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: `transport failed` at `Error`; one `transient failure … retrying` at `Warn` per retry, so two
  - reply: one outbound message, the fixed fallback text

### E2E-LLM-03 — LLM_TEST_500: three attempts, then a fallback reply that repeats byte for byte
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](../LLM.md#deadlines-and-retries),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services), [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `brain.typos_enabled=false` (off answers unchanged and skips the randomness, so the identity claim is exact); the
  double answers `500` on every call (`chat-completions-retry-500.json`). [RUNTIME § Health
  endpoint](../RUNTIME.md#health-endpoint) and [EVENT_FLOW](../EVENT_FLOW.md#a-message-end-to-end) fix the fallback as
  a constant string and never print its literal, so the reply assertion below is identity across runs, not a copied
  literal
- **Action:** the husband sends a text message whose last words are `LLM_TEST_500`
- **Assert:**
  - reply: one outbound message, its text byte-identical to the text the same case sends twice
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows three attempts of that turn's reply completion, the count that marker's table row prints
  - metrics: `llm_requests_total{status="unavailable"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: one `Error` line carrying `trace_id` and naming no message text

### E2E-LLM-04 — LLM_TEST_429: a Retry-After refusal counted as rate_limited
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](../LLM.md#deadlines-and-retries),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `brain.typos_enabled=false`; the double answers `429` with `Retry-After: 1` (`chat-completions-rate-limit-429.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_429`
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows three attempts of the reply completion (a 429 is in the retried set)
  - metrics: `llm_requests_total{status="rate_limited"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: one `HTTP 429` at `Error`; one `brain: llm failed` carrying the word `rate_limited`
  - reply: one outbound message, the fixed fallback text

### E2E-LLM-05 — LLM_TEST_TIMEOUT: the 45 s deadline cuts a 50 s answer and is never retried
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](../LLM.md#deadlines-and-retries),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `brain.typos_enabled=false`; the double answers `200` after 50 s against the client's 45 s total deadline
  (`chat-completions-timeout.json`); the run waits the deadline
- **Action:** the husband sends a text message whose last words are `LLM_TEST_TIMEOUT`
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows exactly one attempt of the reply completion — a timeout is never retried
  - metrics: `llm_requests_total{status="timeout"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: no `transient failure … retrying` line at any level
  - reply: one outbound message, the fixed fallback text

### E2E-LLM-06 — LLM_TEST_MALFORMED: a truncated body is one invalid_response, one attempt
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](../LLM.md#deadlines-and-retries),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `brain.typos_enabled=false`; the double answers `200` with a truncated JSON body (`chat-completions-malformed.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_MALFORMED`
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows exactly one attempt — a 200 the client rejects is not in the retried set
  - metrics: `llm_requests_total{status="invalid_response"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: one `llm: rejecting completion` at `Error` naming what was wrong and no content
  - reply: one outbound message, the fixed fallback text

### E2E-LLM-07 — LLM_TEST_EMPTY: finish_reason length with empty content is invalid_response
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](../LLM.md#deadlines-and-retries),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services), [LLM § The reply contract](../LLM.md#the-reply-contract)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `brain.typos_enabled=false`; the double answers `200`, `finish_reason: "length"`, empty `content`
  (`chat-completions-empty.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_EMPTY`
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows exactly one attempt of the reply completion
  - metrics: `llm_requests_total{status="invalid_response"} += 1`; `tg_messages_sent_total{status="ok"} += 1`
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: one `llm: rejecting completion` at `Error`; one `brain: llm failed` carrying the word `invalid_response`
  - reply: one outbound message, the fixed fallback text

### E2E-LLM-08 — The embedding call: its own endpoint, one attempt, a wrong size counted and skipped
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Embeddings](../LLM.md#embeddings),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services), [RULE-MEMORY-05](../DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true` routes the embedding call to the double too); fresh DB;
  `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`; the single `llm.embedding_providers` entry with
  `dimension=512` against the double's fixed
  768-dimension answer (`embeddings-success.json`, `__files/llm/embeddings-success.json`)
- **Action:** the husband sends a markerless text message and the store embeds it
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows every `POST /v1/embeddings` standing alone — the 2 s connect / 10 s total call is made once, never retried
  - metrics: `embedding_requests_total{status="dimension_mismatch"} ≥ 1` — the stored message and the reply both
    ask, so a run counts both; `llm_provider_requests_total{provider="local-nomic",status="error"} ≥ 1`
  - db: no `embeddings` row carries that message's `message_row_id` — a wrong size is a counted skip, never a comparison
  - log: one `Warn` for the skipped embedding
  - reply: the turn is answered; a missed embedding never costs a reply

### E2E-LLM-09 — The turn's two schema tails are selected by response_format, never by a marker
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Structured side calls](../LLM.md#structured-side-calls),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services), [RULE-MEMORY-06](../DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it)
- **Setup:** `app/config.local-wiremock.json`; fresh DB; `metrics_bind=127.0.0.1:9090`; `brain.live_reply=false`;
  `logging.level=DEBUG`; the two mappings `chat-completions-facts.json` and `chat-completions-mood.json`, matched by
  the schema's name in `response_format`
- **Action:** the husband sends a markerless text message that states one fact
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows the reply's POST first, then one `facts` POST and one `mood` POST
  - action: each tail POST names its schema in `response_format` and no marker rule matched it — the tails are selected by that schema's name, not by a marker
  - action: the mood request carries `max_tokens 64` — the proposal's output reserve, never wider than the configured 1,024
  - trace: the turn's journal holds a `facts_extract` row and a `mood_proposal` row beside its `model_turn` row
  - metrics: `facts_written_total += 1`; `mood_proposals_total{outcome="applied"} += 1`; `llm_requests_total{status="ok"} += 1` for the reply alone
  - db: `facts` holds one row for the chat — the mapping's `key` and `value` with a `confidence` in 0..1
  - log: `brain: fact stored` and `brain: mood proposal applied` at `Debug`, and no `Warn` for either tail

### E2E-LLM-10 — An empty outbound text is refused whole before TDLib
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-CONTENT-01](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract)
- **Setup:** the configured graph in one process — the fake `ITdClient`, the in-process bus, the log capture, the
  recording `ITelemetry`, a temp DB file; the chat authorized
- **Action:** the runner publishes a `SendMessageCommand` for that chat whose text is empty
- **Assert:**
  - reply: nothing is sent
  - action: the fake client's request log holds no `sendMessage`
  - metrics: `tg_messages_sent_total{status="dropped"} += 1`
  - log: one `Error` line `sendMessage rejected trace_id={t} chat_id={c} error_code=104 (channel_send_fail) — empty text`

### E2E-LLM-11 — An outbound command with attachments is refused whole, never sent without them
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-CONTENT-02](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [EVENT_FLOW § The error contract](../EVENT_FLOW.md#the-error-contract)
- **Setup:** the same graph fixture — fake `ITdClient`, in-process bus, log capture, recording `ITelemetry`, temp DB;
  the chat authorized
- **Action:** the runner publishes a `SendMessageCommand` for that chat carrying its text and two attachments
- **Assert:**
  - reply: nothing is sent — the text alone would be an execution the publisher could not see
  - action: the fake client's request log holds no `sendMessage`
  - metrics: `tg_messages_sent_total{status="dropped"} += 1`
  - log: one `Error` line with the command's `trace_id`, its `chat_id` and `{n} attachment(s) — this build sends text only`

### E2E-LLM-12 — A text past Telegram's limit goes out as consecutive messages, cut off a code point
- **Tag:** [auto-e2e] · drive=graph · source: [RULE-CONTENT-03](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [EVENT_FLOW § 4. The channel executes the reply](../EVENT_FLOW.md#4-the-channel-executes-the-reply)
- **Setup:** the same graph fixture; the chat's limiter bucket holds enough tokens for both parts
- **Action:** the runner publishes a `SendMessageCommand` whose text is 2049 astral emoji — 4098 UTF-16 code units
- **Assert:**
  - reply: two messages in order, the first 2048 emoji and the second the one left over; the count is in UTF-16 units, so 2048 are one part
  - action: the fake client's request log holds two `sendMessage` calls, the first the reply and the rest plain messages of the chat
  - action: no part splits an astral character — each cut lands on a code-point boundary
  - log: no refusal line: a split part is a normal `sendMessage`, not a dropped one

## Notes

- **A call turn is unit-level only in this build.** The double has no tool scenario and answers no call turn, so no
  mock run produces one
  ([LOCAL § Test double](../LOCAL.md#test-double-for-http-services)); no `[auto-e2e]` case here can produce a turn with
  calls, and `tool_exec` is a step name that arrives with its phase ([RUNTIME § Turn traces](../RUNTIME.md#turn-traces)).
  The call grammar — at most four calls, an argument object of at most 8 KiB, the assistant `tool_calls` turn replayed
  with one `role: "tool"` turn per call id and a missing or repeated id synthesized as `call_<round>_<index>` — is
  pinned field by field by `lib/infra/llm/tests/llm_test.cpp` ([LLM § What pins this contract](../LLM.md#what-pins-this-contract)),
  which is why `llm_tool_rounds`, `tool_calls_total{tool,status}` and `tool_latency_seconds` carry no case in this file.
- **The client-side bounds a socket cannot show** — the 2 s connect and 45 s total per attempt, the 250 ms and 1 s backoff,
  the extraction's 10 s with one retry and the proposal's 10 s with none — are asserted here only through the attempt
  count in the double's log; `facts_schema_test.cpp` pins the bounds themselves.
- In a `drive=graph` case a `metrics:` expression is read from the recording `ITelemetry`, because a graph run opens no
  socket; the family names and label sets are the documented ones either way.
