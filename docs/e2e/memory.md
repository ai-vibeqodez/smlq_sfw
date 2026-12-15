# Memory scenarios

What the conversation store keeps, what the prompt is built from, and what retention deletes. Every case is a
`drive=graph` run with a deterministic clock, scripted `ILLMClient`/`ITranscriber`, and the run's own SQLite file read directly.

**Sources:** [DOMAIN_RULES § Memory](../DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it), [MEMORY](../MEMORY.md), [EVENT_FLOW § A message, end to end](../EVENT_FLOW.md#a-message-end-to-end),
[CONFIGURATION § Keys](../CONFIGURATION.md#keys), [E2E_SCENARIOS § The assertion surfaces](../E2E_SCENARIOS.md#the-assertion-surfaces).

Shared ids: the husband is `telegram.husband_user_id=1000`, an admitted contact `301`, the account's own id `900`; chat
`1000` is the husband's and `301` the contact's. A `db:` predicate reads the run's `storage.path` file after the turn,
and every `+=` is the delta over the case's Action. `brain.typos_enabled=false` and `facts.enabled=false` unless a case
says otherwise, so the reply is byte-for-byte the model's text; a stored date is the store's UTC `YYYY-MM-DDTHH:MM:SSZ`.

### E2E-MEMORY-01 — Both directions are stored under Telegram's own ids and dates
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-01, [MEMORY § The database](../MEMORY.md#the-database)
- **Setup:** graph on a fresh temp DB; fake `ITdClient`: `getContacts` answered with nobody, `updateNewChat` names
  chat `1000` `chatTypePrivate`, `updateUser` names `1000` `userTypeRegular`; the scripted `ILLMClient` answers the
  reply `готово`; the writer is started; the fake send returns Telegram id `9001`.
- **Action:** the husband sends text `привет` (`message_id` `2001`, `date_` `1765000000`) into chat `1000`; the fake
  client delivers the reply with Telegram id `9001` dated `1765000001`.
- **Assert:**
  - db: one row in `conversation_messages` for `(chat_id='1000', message_id='2001')` with `direction='in'`,
    `sender_user_id='1000'`, `text='привет'`, `created_at='2025-12-06T05:46:40Z'` and `source='live'`
  - db: one row for `(chat_id='1000', message_id='9001')` with `direction='out'`, `text='готово'`,
    `created_at='2025-12-06T05:46:41Z'`, `source='live'`
  - reply: exactly one outbound message, its text `готово`
  - metrics: `memory_save_total{status="ok"} ≥ 2` — both directions cost a save, embeddings included

### E2E-MEMORY-02 — A send Telegram refused stores nothing
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-01, [MEMORY § The database](../MEMORY.md#the-database)
- **Setup:** graph on a fresh temp DB; the writer is started; the fake `ITdClient` answers the reply's `sendMessage`
  with a TDLib error `400` and no message, so the send outcome publishes no `MessageSentEvent`.
- **Action:** the husband sends `message_id` `2002` (`date_` `1765000001`) into chat `1000`; the reply is attempted
  and refused.
- **Assert:**
  - db: exactly one row in `conversation_messages` for the run, for `message_id='2002'` and `direction='in'`; no row
    has `direction='out'`
  - log: one `Error` line containing `channel_tg: message send failed` and `(channel_send_fail) tdlib code 400`
  - metrics: `tg_messages_sent_total{status="error"} += 1`; `memory_save_total{status="ok"} += 1`

### E2E-MEMORY-03 — A voice note is stored as its transcript, keeps its kind, and is embedded once
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-01, RULE-MEMORY-05,
  [MEMORY § Prompt](../MEMORY.md#prompt)
- **Setup:** graph on a fresh temp DB; `media.transcription.endpoint` set, which turns hearing on; the fake `ITdClient`
  returns the note's bytes for `download_media`; the fake transcriber answers `его слова` (42 s); the scripted
  `ILLMClient` embeds with model `nomic-embed-text-v1.5`; the writer is started; `logging.level=DEBUG`.
- **Action:** the husband sends one voice note (`message_id` `2003`, `date_` `1765000002`, 42 s, 1 MiB, no
  `messageText`).
- **Assert:**
  - db: exactly one row in `conversation_messages` for `message_id='2003'`, with `kind='voice'`, `text='его слова'`
    and `direction='in'`; no second row for the same ids
  - db: exactly one `embeddings` row joins that message, with `model='nomic-embed-text-v1.5'`; no embedding request
    carried an empty input — the placeholder that arrived before the transcript was stored without a vector
  - action: the embedding double received one request whose input is exactly `его слова`
  - reply: the completion request carries the current message as `[voice note 42 s] ` in front of the frame of `его слова` (RULE-MEMORY-07)
  - log: no `app: embedding skipped` and no `app: media text skipped` for the run

### E2E-MEMORY-04 — A write SQLite refused is one Error and one counter, and the reply still goes out
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-02, [MEMORY § Failures](../MEMORY.md#failures)
- **Setup:** graph on a fresh temp DB; the writer is started; a second SQLite connection on `storage.path` holds
  `BEGIN IMMEDIATE` and releases it when the first `memory_db_busy` line appears; the scripted `ILLMClient` answers
  `ok`.
- **Action:** the husband sends `message_id` `2004` (`date_` `1765000003`) into chat `1000`, whose inbound save is
  the write the lock refuses.
- **Assert:**
  - log: exactly one `Error` line containing `save failed: database is locked (sqlite 5)` and
    `code=402 (memory_db_busy)`
  - metrics: `memory_save_total{status="error"} += 1`; `sqlite_errors_total{kind="busy"} += 1`
  - db: no row for `message_id='2004'`; the reply's own row exists with `direction='out'` once the lock is released
  - reply: the turn is answered despite the lost inbound row

### E2E-MEMORY-05 — A failed history read answers from the system text and the burst alone
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-02, RULE-MEMORY-04,
  [MEMORY § Prompt](../MEMORY.md#prompt)
- **Setup:** graph on a fresh temp DB; before the graph starts the runner inserts one row for chat `1000` with
  `created_at='not-a-time'` (raw SQL, so the store never wrote it); `logging.level=DEBUG`; the writer is started.
- **Action:** the husband sends `message_id` `2005` (`date_` `1765000004`, text `привет`) into chat `1000`.
- **Assert:**
  - log: one `Error` line containing `recent: stored created_at is not the store's ISO-8601 form` and
    `code=403 (memory_schema_error)`
  - log: one `Warn` line containing `brain: history unavailable` and `code=memory_schema_error — answering without it`
  - metrics: `memory_read_total{status="error"} += 1`; `sqlite_errors_total{kind="schema"} += 1`
  - action: the recorded completion request holds exactly two messages — the system text and the current `привет` —
    and no row the malformed store read would have returned
  - reply: one outbound message

### E2E-MEMORY-06 — A failed embedding costs the recall, never the message or the reply
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-02, RULE-MEMORY-05,
  [MEMORY § Recall](../MEMORY.md#recall)
- **Setup:** graph on a fresh temp DB; one earlier message of chat `1000` is already stored, so the turn has a history
  to query; the scripted `ILLMClient` answers the recall rewrite `что случилось` and every other `generate` `ok`,
  every `embed` with `llm_unavailable`; `logging.level=DEBUG`.
- **Action:** the husband sends `message_id` `2006` (`date_` `1765000005`, text `расскажи`) into chat `1000`.
- **Assert:**
  - log: two `Warn` lines containing `app: embedding skipped` and `— the message stays stored` with
    `code=llm_unavailable` (the inbound message and the reply); one `Warn` line containing
    `brain: recall embedding failed` and `— answering without it`
  - metrics: `embedding_requests_total{status="error"} += 3` — the inbound message, the reply and the recall query;
    `recall_gate_total{status="searched"} += 1`; `query_rewrite_total{status="ok"} += 1`
  - db: a row for `message_id='2006'`; no `embeddings` row for it
  - reply: one outbound message, and the recorded completion request carries no `Ранее в этом разговоре:` section

### E2E-MEMORY-07 — The prompt window is the newest 24 messages, oldest first
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-04,
  [MEMORY § Prompt budget](../MEMORY.md#prompt-budget)
- **Setup:** graph on a fresh temp DB; before the turn the runner stores 30 messages in chat `1000` through
  `IMemoryStore::save`, ids `100`–`129`, one minute apart with `129` newest, alternating `direction`; the graph's
  `MemoryWriter` is not started, so the current message cannot enter the window; `logging.level=DEBUG`.
- **Action:** the husband sends `message_id` `2007` (`date_` `1765001000`, text `свежее`) into chat `1000`.
- **Assert:**
  - log: one `Debug` line `brain: prompt trace=… messages=26 selected=25` with `recent_cut=false`
  - action: the recorded reply completion request's messages are, in order, the system text, ids `106`–`129` as
    alternating `user`/`assistant` turns oldest first, then `свежее` as `user`
  - reply: one outbound message

### E2E-MEMORY-08 — The window is cut oldest-first at 2,000 tokens, whole messages only
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-04,
  [MEMORY § Prompt budget](../MEMORY.md#prompt-budget)
- **Setup:** graph on a fresh temp DB; before the turn the runner stores 30 messages in chat `1000`, ids `100`–`129`,
  one minute apart, each a single 2,400-byte run (800 estimated tokens, `ceil(bytes / 3)`); the writer is not started;
  `logging.level=DEBUG`.
- **Action:** the husband sends `message_id` `2008` (`date_` `1765001001`, text `коротко`) into chat `1000`.
- **Assert:**
  - log: one `Debug` line `brain: prompt trace=… messages=4 selected=2` with `recent_cut=true`
  - action: the recorded reply completion request's window holds exactly the two newest stored texts (`128`, then
    `129`) and no older one; the model is never handed a truncated message
  - reply: one outbound message

### E2E-MEMORY-09 — Recall is chat-scoped, reranks its candidates, reads its best hits as dialogue and rewrites a short follow-up
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-05, [MEMORY § Recall](../MEMORY.md#recall)
- **Setup:** graph on a fresh temp DB; before the turn the runner stores 40 messages in chat `1000` (ids `100`–`139`,
  one minute apart) and one in chat `301` (id `700`), each with an `embeddings` row of `model='nomic-embed-text-v1.5'`
  and dimension 768; ids `100`–`107` of chat `1000` and the chat `301` row carry the query vector, `108`–`115` a
  half-similar one and `116`–`139` a barely-similar one; `llm.rerank_endpoint` is set, and the scripted `ILLMClient` answers the recall rewrite `что было вчера`, every other `generate` `ok`, every `embed` with the query vector and every rerank with the highest scores for the texts of ids `110`–`117`; the writer is not started; `logging.level=DEBUG`.
- **Action:** the husband sends `message_id` `2009` (`date_` `1765001002`, text `напомни`) and then `message_id`
  `2013` (`date_` `1765001004`, text `ок`) into chat `1000`.
- **Assert:**
  - log: one `Debug` line `brain: recall … frames=1 selected=8 model='nomic-embed-text-v1.5'` with `cut=false`, then one
    `brain: recall skipped trace=… reason=low_information`
  - action: the rewrite request's first system message is the static persona prefix, its second the instruction; its user text is the last three turns and its bound is 5 s with no retry; the first embed
    input is `что было вчера`; the rerank request's query is `что было вчера` and its documents are the texts of ids
    `108`–`123`; the first reply completion request's excerpt section has exactly eight `- [YYYY-MM-DD] user|assistant:` lines, one per id `108`–`115`, none from `100`–`107` or `116`–`139`, none from chat `301`, in chronological order;
    the second has no `Ранее в этом разговоре:` section and still the window
  - metrics: `memory_search_hits_count += 1`; `memory_search_hits_sum += 16`; `memory_search_top_score_count += 1`;
    `rerank_requests_total{status="ok"} += 1`; `rerank_latency_seconds_count += 1`; `recall_gate_total{status="searched"} += 1`; `recall_gate_total{status="skipped"} += 1`; `query_rewrite_total{status="ok"} += 1`; `query_rewrite_total{status="skipped"} += 1`

### E2E-MEMORY-10 — Only the husband's chat feeds the fact store by default
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-06,
  [MEMORY § Facts](../MEMORY.md#facts), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** graph on a fresh temp DB; `facts.enabled=true`, `facts.extract_contacts=false` (the defaults); contact
  `301` and husband `1000` admitted; one stored fact (`drink`, `кофе`, `0.5`) in chat `1000`; the scripted `ILLMClient`
  answers `ok` and the `facts` schema with `{"facts":[{"key":"drink","value":"чай","confidence":0.9}]}`; `logging.level=DEBUG`.
- **Action:** the contact `301` sends `message_id` `2010` stating a drink and the husband sends `message_id` `2011`
  stating a different one; both turns are answered.
- **Assert:**
  - action: exactly one `facts`-schema generation for the run, follows the husband's reply and never the contact's;
    its first system message is the static persona prefix, the next the instruction, then `drink: кофе` before the burst
  - db: one `facts` row for `chat_id='1000'` (`key='drink'`, `value='чай'`, `confidence=0.9`); none for
    `chat_id='301'`
  - metrics: `facts_written_total += 1`; `facts_rejected_total += 0`
  - log: one `Debug` line `brain: fact stored` naming `key='drink'`; no record of the run contains the value `чай` at
    any level

### E2E-MEMORY-11 — A fact below facts.min_confidence stays stored and out of the prompt
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-06,
  [MEMORY § Prompt section](../MEMORY.md#prompt-section), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** graph on a fresh temp DB; `facts.enabled=false` — the extraction is off; `facts.min_confidence=0.6`; two
  stored facts for chat `1000`: `(drink, чай, 0.9)` and `(job, врач, 0.5)`; the scripted `ILLMClient` answers `ok`;
  `logging.level=DEBUG`.
- **Action:** the husband sends `message_id` `2012` (`date_` `1765001003`, text `привет`) into chat `1000`.
- **Assert:**
  - log: one `Debug` line `brain: facts in prompt … used=1` with `cut=false`
  - action: the recorded completion request's facts section is `Что я знаю о собеседнике:` followed by one
    `- drink: чай` line, with no `job: врач`
  - db: both `facts` rows remain — the floor is the read's, not a delete
  - metrics: `facts_used_total += 1`; `facts_written_total += 0` — `facts.enabled=false` skipped the tail

### E2E-MEMORY-12 — Retention deletes only what is older than 365 days, at local 03:00
- **Tag:** [auto-e2e] · drive=graph · source: RULE-MEMORY-03,
  [MEMORY § Retention](../MEMORY.md#retention)
- **Setup:** the runner builds the app's `RetentionJob` over a fresh temp DB with `storage.retention_days=365`, a
  wall clock that reads `2025-12-09T02:59:59Z` once and then `2025-12-09T03:00:00Z`, the calendar fixed to UTC, and a
  recording sleeper that returns immediately on its first wait and throws `OperationCanceledException` on its second;
  five stored messages in chat `1000` at `2024-12-09T02:59:59Z`, `2024-12-08T00:00:00Z`, `2024-12-09T03:00:00Z`,
  `2025-12-08` and `2025-12-09T02:00:00Z`, the first two and the fourth carrying an `embeddings` row.
- **Action:** start the job, let the first wake-up complete, cancel it, and read the DB.
- **Assert:**
  - db: the two rows older than the cutoff are gone and their `embeddings` rows with them; the rows at
    `2024-12-09T03:00:00Z`, `2025-12-08` and `2025-12-09` remain — the cutoff is exclusive
  - log: one `Info` line `memory: retention removed=2 older than 365 days`
  - metrics: `memory_delete_total{status="ok"} += 1`
  - action: the sleeper's first wait was exactly `00:00:01` — the job sleeps to the next local 03:00, not to an
    interval

## Notes

- A fragment quoted with `…` stands for fields the case does not spell out: a runner matches the quoted fragments
  byte-for-byte plus the placeholder bindings, never a tail the catalog does not give.
- `facts.enabled` gates the extraction only; the prompt's facts section is the store's read.
- `embeddings` cascade with their messages; the journal's prune is [Observability](observability.md)'s.
