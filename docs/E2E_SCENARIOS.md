# E2E scenarios

The catalog of end-to-end verification: one file per domain under `docs/e2e/`, one case per observable behaviour of
the running bot. It is an **executable specification, not prose** — each `[auto-e2e]` case is a test of `make e2e`,
with no design decisions left, so every case states its inputs as data and its expectations as assertions on surfaces
a runner can read. It covers **implemented behaviour only**: a `planned` rule gets its case with the phase that first
ships a caller. Every `[auto-e2e]` case is implemented: `make e2e-coverage-check` fails the pull request whose case
has neither a test tag nor a process case.

## How to read a case

A case is a `###` heading and five fields. The heading form is fixed, because it is the ID a test is named after:

```markdown
### E2E-LLM-01 — every completion fails: two retries, then the fixed fallback
- **Tag:** [auto-e2e] · drive=process · source: [LLM § Deadlines and retries](LLM.md#deadlines-and-retries),
  [LOCAL § Test double](LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`); fresh DB; `brain.typos_enabled=false`;
  the double answers every completion `500` (`chat-completions-retry-500.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_500`
- **Assert:**
  - reply: one outbound message, its text identical to the text the same case sends twice
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows 3 completion POSTs for that turn
  - metrics: `llm_requests_total{status="unavailable"}` += 1; `tg_messages_sent_total{status="ok"}` += 1
  - trace: the turn's journal holds one `model_turn` step with `status='fallback'`
  - log: one `Error` line carrying `trace_id` and naming no message text
```

| Field | Contract |
|---|---|
| **ID** | `E2E-<KIND>-<NN>`, `KIND` the file's token from the table at the end (§ The files), `NN` two digits, stable for the life of the case. Renumbering is a rename of every test built from it. |
| **Tag** | Exactly one of `[auto-e2e]` / `[manual-live]`, then `drive=` (§ The drive surfaces), then `source:` — the `RULE-*` IDs and doc sections the case comes from. A doc sentence quoted here is byte-identical. |
| **Setup** | Everything the runner must build, as data: a named config file or `key=value` overrides, the named double mapping or marker, the seed rows, the fake's state, the clock if time matters. A second runner reading it reaches the same starting state. |
| **Action** | One trigger, named concretely: the update injected, the message sent and by whom, the CLI invocation, the file edit. |
| **Assert** | A bullet list, one line per signal, each `<surface>: <expression>` (§ The assertion surfaces). An expression is an exact string, a comparison (`==`, `≥`, `+=`, `not exists`), a SQL predicate naming table and columns, a metric with its full label set, or a log substring/regex. A `[manual-live]` case adds **Auto-blocked:** — the seam that would automate it. |

## The assertion surfaces

| Prefix | What a runner reads |
|---|---|
| `reply:` | the text, count and order of what the bot sends into the chat — an outbound `SendMessageCommand` in a graph run, the message the operator sees in a live one |
| `action:` | a side effect beyond the reply: the fake client's request log (`setChatTyping`, `viewMessages`), the double's request count, a Telegram management call |
| `db:` | a predicate over the run's SQLite file: `conversation_messages`, `facts`, `deferred_turns`, `embeddings`, `turn_traces`, `web_documents`, `provider_usage` |
| `trace:` | the turn journal as the operator reads it: a `model_turn` / `facts_extract` / `mood_proposal` step and its `status`, or the `--traces` and `--trace` output |
| `metrics:` | a `GET /metrics` sample: family, full label set, `==` an absolute or `+=` a delta. Label values are the fixed enums in [RUNTIME § Health endpoint](RUNTIME.md#health-endpoint) — an id never becomes a label |
| `health:` | the health server's answer: a `GET /health` line as `name value`, or `/ready`'s HTTP status and one body line per failing condition |
| `log:` | a record's level and wording, or its **absence** (the secret rules) — the captured records of a graph run, the file sink of a process run |
| `exit:` | the process's code, one of the four in [RUNTIME § Exit codes](RUNTIME.md#exit-codes) |

## The drive surfaces

| `drive=` | What it is | Tag |
|---|---|---|
| `graph` | the configured graph in one process, with `channel_tg`'s test seams: the fake `ITdClient`, the in-process bus, the injected steady clock, the log capture and the recording `ITelemetry`. No socket, no Telegram; the DB is a temp file | `[auto-e2e]` |
| `process` | the app's own bootstrap, started by the runner with its own `--config` and a scripted `ITdClient` (`build/<preset>/app/tests/e2e/smlq_sfw_e2e_app`) against the WireMock double and its own HTTP surfaces; a command or an exit code that never starts a channel runs the installed `dist/<preset>/bin/smlq_sfw` instead. Asserts over `/health`, `/metrics`, the double's `__admin` log, the run's DB and log file, and the exit code | `[auto-e2e]` |
| `telegram-live` | a real account or a real model server: QR, phone-code and 2FA entry, Telegram's own delivery and read state, proxy reachability, dashboard rendering | `[manual-live]` |

`drive=graph` is the default: an inbound message, a limiter drop or a lane order needs no live account, because the
fake client injects the update and every signal is already an assertion target. `drive=process` is for what only a
real process shows — an exit code, an HTTP endpoint, a file sink, a stub mapping's retry count.

## The `make e2e` contract

- one test case per `E2E-<KIND>-<NN>`, named by its ID, in a `docs/e2e/<domain>.md`-shaped suite;
- a case's `Setup` is the fixture, its `Action` the single stimulus, its `Assert` list the assertions, in order;
- `[auto-e2e]` cases run; `[manual-live]` cases are an operator checklist and are never run by the gate;
- `make e2e` is on demand and **not** part of `make local-gate`, exactly as `make eval` is not
  ([EVALS](EVALS.md)): a gate stays fast, offline and deterministic. It is strict: an `[auto-e2e]` case with no
  implementation fails the run (`--allow-missing` reports it without failing, for an in-flight task; no CI job honours
  that switch, since a case lands together with its implementation);
- CI runs the suite on every pull request and every push to `main` as its own job: every `[auto-e2e]` case against
  the built binaries, the `drive=process` ones against the local double, and a red case fails it by name;
- `make e2e-coverage-check`, the text-only floor of that strictness, runs beside it: an `[auto-e2e]` case with no
  `[E2E-<KIND>-<NN>]` tag in a `.cpp` under `app/` or `lib/` and no process case fails it by name; the built
  binary's listing stays the authority of `make e2e`;
- a case that no longer describes the bot is a defect: a commit that changes observable behaviour updates its
  `Assert` lines, adds the case a new behaviour needs, or deletes the case of a behaviour that is gone.

## The files

| File | ID token | What it pins | Sources |
|---|---|---|---|
| [Access](e2e/access.md) | `ACCESS` | who may talk to the bot, how the allowlist is built and follows Telegram, and how a login is refused | [RULE-ACCESS](DOMAIN_RULES.md#access--who-may-interact), [DEPLOYMENT § First-time login](DEPLOYMENT.md#first-time-login) |
| [Inbound filter](e2e/inbound-filter.md) | `CHAT` | every reason a message is not answered, its drop line and its count | [RULE-CHAT](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered) |
| [Rate](e2e/rate.md) | `RATE` | the four token buckets, the flood pause, what a refusal costs, and that a send TDLib refuses is counted | [RULE-RATE](DOMAIN_RULES.md#rate--how-much), [RULE-CONTENT-06](DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported) |
| [Turn flow](e2e/turn-flow.md) | `BRAIN` | one lane, coalesced bursts, the husband's priority, proactive and deferred turns | [RULE-BRAIN](DOMAIN_RULES.md#brain--in-which-order-conversations-are-answered), [EVENT_FLOW](EVENT_FLOW.md#a-message-end-to-end) |
| [Model reply](e2e/llm-reply.md) | `LLM` | the reply contract, its deadlines and retries, the fallback, and the side calls | [LLM](LLM.md#the-reply-contract), [LOCAL § Test double](LOCAL.md#test-double-for-http-services) |
| [Model providers](e2e/providers.md) | `PROVIDER` | the ordered chat and embedding lists, a retryable failure's fallthrough, a daily cap's skip, and the provider labels | [LLM § Fallthrough](LLM.md#fallthrough), [CONFIGURATION § Keys](CONFIGURATION.md#keys), [RUNTIME § Health endpoint](RUNTIME.md#health-endpoint) |
| [Photos](e2e/photos.md) | `PHOTO` | what a picture request becomes: `take_photo` answered at once and authorised by the sender alone, one ComfyUI job from the template on the shared workflow volume to a validated picture — its caps, its deadline, and the ways a job fails — and how the channel then delivers a picture into the chat as a photo | [RULE-RATE-10](DOMAIN_RULES.md#rate--how-much), [RULE-CONTENT-06](DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported), [RULE-CONTENT-08](DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported), [LLM § Drawing](LLM.md#drawing-the-image-generator), [EVENT_FLOW](EVENT_FLOW.md#a-message-end-to-end) |
| [Voice](e2e/voice.md) | `VOICE` | what a voice request becomes: `record_audio` authorised by the sender alone and answered once the note exists, one Piper synthesis over Wyoming to an OGG/Opus note kept in the cache, and how the channel delivers it into the chat as a voice note | [RULE-CONTENT-08](DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported), [RULE-CONTENT-06](DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported), [RULE-RATE-03](DOMAIN_RULES.md#rate--how-much), [LLM § Speech](LLM.md#speech-the-synthesizer), [EVENT_FLOW](EVENT_FLOW.md#a-message-end-to-end) |
| [Web](e2e/web.md) | `WEB` | what an allowlisted fetch becomes: one public HTTPS address — a page or a configured feed — to a bounded, sanitized document, with the address rule at every hop, the body and text caps, one Warn and one counter per refusal or failure, the `web` section and its families, and the feeds polled into the store every fifteen minutes under the dedup window | [CONFIGURATION](CONFIGURATION.md#keys), [EVENT_FLOW](EVENT_FLOW.md#a-web-document), [MEMORY § Schema](MEMORY.md#schema), [RUNTIME](RUNTIME.md#health-endpoint) |
| [Web retrieval](e2e/web-retrieval.md) | `WEB` | what a stored document becomes for a turn: its chunks and their embeddings under the poll, and the prompt's web section — the chunks the turn's own recall embedding retrieves, or the newest documents when it retrieves none — inside the per-turn nonce fence, whole or dropped whole | [EVENT_FLOW § A web document](EVENT_FLOW.md#a-web-document), [MEMORY § Schema](MEMORY.md#schema), [MEMORY § Prompt](MEMORY.md#prompt), [RULE-MEMORY](DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it) |
| [Live reply](e2e/live-reply.md) | `LIVE` | the streamed reply sent as consecutive messages behind a typing indicator and a pause paced by the chat's `sendMessage` quota, the two ways a stream fails, and a five-piece reply delivered whole at the default quota | [RULE-CONTENT-09](DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported), [RULE-RATE-03](DOMAIN_RULES.md#rate--how-much), [EVENT_FLOW](EVENT_FLOW.md#a-reply-sent-while-it-is-written) |
| [Attitude](e2e/attitude.md) | `ATTITUDE` | a contact's standing — closeness and trust one row per chat — and the one line the prompt always states after the persona: the husband's chat says so, a contact's carries the label code derived, the proposal reads the exchange inside the untrusted-data frame, and the caps are what an exchange can buy. | [RULE-MEMORY-08](DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it), [MEMORY § Attitude](MEMORY.md#attitude), [MEMORY § Prompt](MEMORY.md#prompt) |
| [Memory](e2e/memory.md) | `MEMORY` | what is stored, what the prompt is built from, and what retention deletes | [RULE-MEMORY](DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it), [MEMORY](MEMORY.md) |
| [Backup](e2e/backups.md) | `BACKUP` | the nightly copy of the one database file — made by SQLite, verified before it counts — and the rotation that keeps seven daily and four weekly backups | [MEMORY § Backups](MEMORY.md#backups), [DEPLOYMENT § Backups and restore](DEPLOYMENT.md#backups-and-restore) |
| [Media](e2e/media.md) | `MEDIA` | what a voice note and an image become: the words the model is answered from, the text the store keeps beside the message, and the provenance and the untrusted-data frame the prompt renders them with | [RULE-CHAT](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), [LLM](LLM.md), [MEMORY § Prompt](MEMORY.md#prompt) |
| [Observability](e2e/observability.md) | `OBS` | `/health`, `/ready`, `/metrics`, the log sinks, and the journal's metadata-only rule | [RUNTIME § Health endpoint](RUNTIME.md#health-endpoint), [§ Logging](RUNTIME.md#logging) |
| [Configuration](e2e/configuration.md) | `CONFIG` | which file is read, what validation refuses, and what a reload applies | [CONFIGURATION § Validation](CONFIGURATION.md#validation), [§ What a reload applies](CONFIGURATION.md#what-a-reload-applies) |
| [CLI and process](e2e/runtime-cli.md) | `CLI` | every flag, the exit codes, and the start-up and shutdown order | [RUNTIME § Command line](RUNTIME.md#command-line), [§ Exit codes](RUNTIME.md#exit-codes) |
| [MCP](e2e/mcp.md) | `MCP` | configured MCP servers' tools in the catalog: discovery, the fail-open down server, the callable server tool and the hung server that delays no other server's call | [RULE-ACCESS-10](DOMAIN_RULES.md#access--who-may-interact), [CONFIGURATION § Keys](CONFIGURATION.md#keys), [RUNTIME § Health endpoint](RUNTIME.md#health-endpoint), [EVENT_FLOW § 3. The intake turns a request into a turn](EVENT_FLOW.md#3-the-intake-turns-a-request-into-a-turn), [DOMAIN_BOUNDARIES § The tool contract crosses as a query](DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query) |

## Ground rules

- **No invented signals.** Every string, metric, label, table column and exit code in an `Assert` line is written in
  the source that case cites. A case that cites something no doc states is wrong, and the doc is not edited to
  match it.
- **A quoted log line is byte-identical.** The wording in [DOMAIN_RULES](DOMAIN_RULES.md#how-to-read-an-entry) is the
  contract a test asserts on; `{chat}`-style placeholders stand for the ids the doc names.
- **One case, one behaviour.** A case may assert on several surfaces, but its `Action` is one stimulus.
- **Files stay small.** `docs/e2e/*.md` are at or below 200 lines; `###` is reserved for cases, `##` for a page's
  own notes. `make docs-check` enforces the ceiling, the index, the case grammar, the tag classes, the assertion
  surfaces and the one-way documentation split over this whole subtree.
