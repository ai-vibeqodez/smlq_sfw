# Runtime

## Command line

| Flag | Effect |
|---|---|
| `--config <path>`, `--config=<path>` | Configuration file; otherwise `SMLQ_CONFIG_PATH`, then `./config.json` |
| `--import-history <path>`, `--import-history=<path>` | Import a Telegram JSON export before the channel starts, then run |
| `--approve-personality <path>`, `--approve-personality=<path>` | Approve a JSON personality profile as the next version, print one record, then exit |
| `--traces` | Print the recent turn traces from the configured database, then exit |
| `--trace <id>`, `--trace=<id>` | Print one turn's steps, then exit |
| `--limit <n>` | How many recent turns `--traces` prints (default `20`, at most `500`) |
| `--eval-turn <case.json>`, `--eval-turn=<case.json>` | Run one eval case through the headless production turn pipeline, print one result, then exit |
| `--temperature <x>` | Sampling temperature for `--eval-turn` (default `0.0`) |
| `--max-tokens <n>` | Reply output reserve for `--eval-turn` (default `512`) |
| `-v`, `--version` | Print version and build metadata, then exit `0` |
| `-h`, `--help` | Print usage, then exit `0` |

`--version` and `--help` run before the logger, configuration, or TDLib are touched. They work in an empty directory and
without credentials, which is what `make smoke` runs against the installed binary.

`--import-history` is a command, not a background job: the run imports the export it names — after the graph is built
and before anything subscribes — prints one summary record, and then starts the channel as usual
([Memory § History import](MEMORY.md#history-import)). The record carries the source, the file hash, the imported,
skipped and quarantined counts, the committed batches and the elapsed time; a message's text never reaches the log.
The file's content is its identity, so importing the same export twice writes nothing. A path the process cannot read
is refused before TDLib or the channel exists (exit `1`), and a failed import ends the run with exit `3` instead of
starting the bot on a memory the operator believed had imported.

`--approve-personality` is an operator command of its own: it reads the profile file, validates it, redacts it and
appends it as the next version of the store the running bot reads, prints one record
(`app: personality approved version=N examples=M redacted=R`), and exits `0` — the bot is started by the next
invocation and reads what was approved. A profile that is not JSON, is past its documented bounds (a non-empty prompt
of at most 8,192 bytes, at most thirty examples of at most 2,000 bytes, a file of at most 64 KiB), carries an unknown
key or an example that is neither a string nor an object of `text` and `mood`, or names a mood outside the three
labels is refused with exit `1` and nothing is written, so the previous version stays in force; a database that cannot
be opened, read or written is exit `3`. The approval is one command per run: `--import-history` and
`--approve-personality` together are refused rather than one silently winning. Neither the persona nor the examples
ever reach the log ([Memory § Personality](MEMORY.md#personality)).

`--traces` and `--trace` are the debug journal's two inspection commands ([§ Turn traces](#turn-traces)). `--traces`
prints up to `--limit` recent turns, each aggregated by its `trace_id` with its step count, token totals, latency, the
tools its steps called and its error count, followed by the per-step breakdown. `--trace` prints one turn. Both read
`storage.path` from the selected config, never start the graph and never need Telegram credentials; a well-formed id
the journal does not know prints `no steps`, and a missing or unreadable database is exit `3`. One command per run:
either of them together with `--import-history` or `--approve-personality` is refused.

`--eval-turn` runs one synthetic eval case through the production turn graph with no Telegram session: the graph gets
a fake channel, an empty read side, an in-memory owner-command half and a temporary SQLite store, and the command
prints one `EVAL_TURN_RESULT` JSON line (the reply, the model's real tool calls and their arguments, the tool results
the model was asked to read, the checkpoint state and token counts), then exits. The pipeline is the one the bot runs;
the reply model is configured as usual, while the eval's embedding, mood and photo generations are neutral answers.
`--temperature` and `--max-tokens` apply to that turn. The case path is checked before the graph is built; a malformed
case, an unknown tool or a turn that does not finish is exit `3`, and the command is refused together with any other
operator command. The suite's page describes the case format and the two modes ([AI evals](EVALS.md)).

Example output:

```text
smlq_sfw 1.1.0
revision=1a2b3c4
build_type=Debug
compiler=GNU 15.3.0
system=Linux x86_64
```

Both `--version` and `--help` need no config file: `app::run` answers `--version` / `--help` before `Logger::Init`, and
the metadata comes from `smlq_sfw/build_info.hpp` (template [cmake/build_info.hpp.in](../cmake/build_info.hpp.in),
linked as `smlq_sfw::build_info`), which the root `CMakeLists.txt` writes when CMake configures, through
[cmake/aw_smlq_sfw__build_info.cmake](../cmake/aw_smlq_sfw__build_info.cmake), from `VERSION`, the configure-time
`CMAKE_BUILD_TYPE` / compiler / system and the git revision — `git rev-parse --short HEAD`, `-dirty` while tracked files
differ from it, `unknown` without a checkout.

the generated `smlq_sfw/build_info.hpp`, namespace `build`, carries `kVersion`, `kGitRevision` and the configure-time
toolchain, and whatever names the build reads it: the `--version` text, the start-up `Info` record, TDLib's
`application_version_`. `.git/HEAD` and `.git/index` are `CMAKE_CONFIGURE_DEPENDS`, and CMake checks those at the start
of every `cmake --build`, so every commit and every `git add` reconfigures first and the revision Ninja compiles is the
tree's own. (Writing it from an always-run build target, as before, was one build stale: Ninja decides what is dirty
before such a target rewrites its output, so a commit that touched nothing else linked `--version` with the previous
revision.) The header is rewritten only when its content changes, so an unchanged revision recompiles nothing.

Every value is a function of the source tree, never of the clock or the build host, so builds of one clean revision stay
deterministic. The same `version` and `revision` open the start-up `Info` record, and `application_version_` tells
Telegram the version — whatever names the build reads `smlq_sfw::build_info`; a version string is never typed a second
time.


## Exit codes

| Code | Meaning |
|---|---|
| `0` | Requested shutdown by SIGINT/SIGTERM, `--version`, `--help`, an approved `--approve-personality`, or a completed `--eval-turn` |
| `1` | Configuration error, inability to bind `metrics_bind`, libcurl failing to initialise, `--import-history` without a path or with a file it cannot read, `--approve-personality` with a path it cannot read, a profile that is not JSON or one past its bounds, a trace command whose id or limit is not the documented shape, or an `--eval-turn` path/temperature/output-reserve the command cannot accept |
| `2` | Telegram channel terminated on its own, TDLib rejected the configured proxy/session, receive failures reached their limit, or Telegram remained unreachable for the configured connection budget |
| `3` | Startup failure such as an unwritable TDLib path, a conversation database that cannot be opened or migrated, a personality database that cannot be opened or written, a failed `--import-history` import, a trace command whose database is missing or unreadable, an eval case that cannot be run to a result, or an unexpected exception |

A non-zero exit allows Compose restart policies and supervisors to take over.

## Turn traces

Every message carries a 16-char hex `trace_id`, carried through the Event Bus. Every LLM generation of a turn is one row
in `turn_traces`, in the same SQLite file as the conversation, keyed by the
turn's `trace_id`. The row is metadata only: `step_index`, `node_name` (`query_rewrite`, `model_turn`, `tool_exec`,
`confirm_interrupt`, `facts_extract`, `mood_proposal` and `attitude_proposal`), `tokens_in`, `tokens_out`,
`latency_ms`, `tool_calls` (the names the model asked for, comma-separated), `status`
(`ok`, `error`, `timeout`, `fallback`) and `created_at`. There is no column — and no log line — for a message, a reply,
a prompt, a tool argument
or a tool result; a field that cannot hold content cannot leak it.

The composition root wraps the one `ILLMClient` in `brain::TracingLlmClient`, so every generation the reply handler
makes is recorded without the handler knowing; the same writer is handed to the turn pipeline, which records one
`tool_exec` step per call that actually ran and a `confirm_interrupt` step when a confirmed tool opens its checkpoint.
A write is asynchronous: the writer owns a second connection and a
bounded queue, `record()` only enqueues, and the turn never waits on SQLite. A failed or dropped write is one `Warn`
and nothing else — tracing can never fail a reply. `stop()` drains the queue after Brain's lane is joined, so the last
turn's steps land before the process exits.

A reply that was asked for as a stream ([LLM § Streaming](LLM.md#streaming)) is one `model_turn` row like any
other, with its latency and its status; its two token counts read `0`, because the stream's contract carries the text
and nothing else. The row records the model's outcome, not the delivery's: a stream that failed behind its first piece
is `fallback` here too, although nothing was sent in its place — whether the fixed text went out is
`reply_chunks_total{status="fallback"}` and the `Warn` that names the pieces
([EVENT_FLOW § A reply sent while it is written](EVENT_FLOW.md#a-reply-sent-while-it-is-written)).

The rows are pruned with the conversation: `storage.trace_retention_days` (default `7`) is how long the journal is
kept, and the same nightly 03:00 cleanup deletes what is older ([Memory § Retention](MEMORY.md#retention),
[Configuration](CONFIGURATION.md#keys)).

`make traces` and `make trace TRACE=<id>` are the convenience wrappers over the two flags and use the run's config
file; `--traces --limit 5` and `--trace 0000000000000001` are the commands themselves. The output is the aggregate a
reader greps by trace id:

```text
0000000000000001 steps=3 tokens=1230/49 ms=4120 tools=find_tools,take_photo errors=0 at=...
   1 model_turn     ok       in=1200 out=40 ms=3800 tools=-
   2 tool_exec      ok       in=0    out=0  ms=40   tools=find_tools
   3 model_turn     ok       in=30   out=9  ms=280  tools=-
```

## Logging

One text record per line — timestamp, thread id, level, source location, message (`trace_id` in the message) — on the
console (colored) and in the rotating file sink (`logging.file`, `logging.max_size_mb`, `logging.max_files` from the
config: appended to, never truncated; empty path = console only). No JSON formatter: nothing consumes the records
structurally. Records are formatted with `fmt`, the library every built string uses, so a type carries one
`fmt::formatter` for its log lines and its built strings; a log call never throws — a formatter that throws drops the
record and reports it on stderr.

The logger is initialised once per process by `app::run()`: `telemetry::Logger::Init("smlq_sfw")` is the console sink
and the flush policy (`Warn` and above are written through before the call returns, the rest once a second), called
before the config is loaded so a config error has a console; `telemetry::Logger::OpenFile(file, max_size_mb, max_files)`
attaches the rotating file sink — appended to on every start, rotated into `smlq_sfw.1.log`, `.2.log`, … with
`logging.max_files` kept — or leaves the logger console-only when the path is empty or the file cannot be opened (a
`Warn`, never a failed start); `telemetry::Logger::Shutdown()` flushes all sinks before exit. A host that calls
`run_configured()` directly makes both calls itself.

The file is the operator's alone to read: it carries chat and user ids, so `OpenFile` makes it owner-only — mode `0600`
on POSIX — before the sink opens it and again on every open the sink makes, a rotation included, so no record is ever
written to a file that is not owner-only. A file an earlier build left readable by others is restricted at start with one
`Warn`. A missing parent directory is created owner-only (`0700`), while one that exists keeps its mode — a host run's
`smlq_sfw.log` sits in the working directory, which is not the log's to tighten. A file that cannot be made owner-only
(a directory in its place, a dangling symlink, another account's file) gets no file sink: one `Warn`, console only. A
log another account reads — a `logrotate` run as a different user — can no longer open it. On Windows the file keeps
the ACL it inherits from its directory, and an owner-only parent is the protection there.

Every record carries the thread id: lines from the receive thread and the pool threads interleave, and a record that
cannot be attributed to a thread cannot be put back in order.

Which level to use, and the secrets that never reach the log, are in
[CODING_CONVENTIONS.md § Logging](CODING_CONVENTIONS.md#logging).

## Health endpoint

The service exposes HTTP on `metrics_bind`.

| Path | Content |
|---|---|
| `/health` | `tg_health_authorized`, `tg_health_connected`, `tg_health_uptime_seconds`, `tg_health_last_received_timestamp_seconds`, `tg_health_last_sent_timestamp_seconds`, and `llm_health_last_ok_timestamp_seconds`; the liveness page, always HTTP 200 |
| `/ready` | The readiness answer: `ready` with HTTP 200 while the session is authorized and connected, every migration of this build ran and the reply model answered at least once since the start; HTTP 503 with one line per failing condition otherwise |
| `/metrics` | Health gauges, the received and sent counters, the `tg_message_processing_seconds`, `llm_generation_latency_seconds` and `llm_tool_rounds` histograms, `llm_requests_total` by outcome and `llm_provider_requests_total`, `llm_provider_tokens_total` and
`llm_provider_skipped_total` by resolved provider and outcome, the brain lane's `brain_waiting_chats` gauge and `brain_messages_dropped_total` counter, the conversation store's `memory_save_total` / `memory_read_total` / `memory_delete_total` counters with `sqlite_errors_total{kind}`, Recall's `embedding_requests_total` counter with the `memory_search_latency_seconds`, `memory_search_hits` and `memory_search_top_score` histograms and the `recall_gate_total{status}` and `query_rewrite_total{status}` counters plus the `rerank_requests_total{status}` counter and `rerank_latency_seconds` histogram, the facts' `facts_written_total`, `facts_rejected_total` and `facts_used_total` counters, History import's `history_import_records_total{status}` and `history_import_batches_total` counters, the personality's `personality_profile_load_total{version}` and `personality_redaction_total` counters with the `personality_version`, `personality_examples` and `personality_approved_timestamp_seconds` gauges, the reload's `config_reload_total{result}` counter with `config_watch_ready`, `config_watch_changes_total` and `config_watch_last_change_timestamp_seconds`, the mood's `mood_updates_total{label}` and `mood_proposals_total{outcome}` counters with `mood_state_load_total` and the `mood_valence` / `mood_arousal` / `mood_energy` / `mood_label{mood}` gauges, a contact's `attitude_updates_total{label}` and `attitude_proposals_total{outcome}` counters, the tools' `tool_calls_total{tool,status}` counter and `tool_latency_seconds{tool}` histogram with the scope guard's `tool_scope_refused_total{tool}` counter and the retrieval metatool's `tool_lookup_total{status}` counter, the streamed reply's
`llm_first_token_seconds` histogram, `reply_stream_failures_total` counter and `reply_chunks_total{status}` counter, the media's `media_received_total{kind,status}` counter with hearing's `transcription_requests_total{status}` counter and `transcription_latency_seconds` histogram seeing's `vision_requests_total{status}` counter and `vision_latency_seconds` histogram, speech's `tts_requests_total{status}` counter and `tts_latency_seconds` histogram with the speech cache's `tts_cache_hits_total` counter and `tts_cache_bytes` gauge, the web's `web_fetch_total{status}` and `web_items_total{status}` counters, `web_fetch_latency_seconds` histogram and `web_bytes` counter with the turn's `web_search_latency_seconds` and `web_search_hits` histograms, the management path's `management_ops_total{op,status}`, `message_ops_total{op,status}` and `group_ops_total{op,status}` counters with `management_latency_seconds{op}` histogram, `media_transfer_bytes{direction}`, `group_membership_changes_total`, `permission_denied_total`, `flood_wait_total` and `confirmation_expiry_total`, Initiative's `proactive_attempts_total`, `proactive_sent_total` and `proactive_suppressed_total{reason}` counters, and MCP's `mcp_servers_total{transport,status}` gauge, `mcp_tool_calls_total{status}` counter and `mcp_tool_latency_seconds` histogram with the catalog's `mcp_tools_discovered` gauge and `mcp_tools_rejected_total{reason}` counter, and the release's `bus_handler_failures_total` counter, `active_chats` / `storage_size_bytes` / `backup_last_success_timestamp_seconds` gauges |

The histograms run to the bound each path has: `tg_message_processing_seconds` to 60 s, `llm_generation_latency_seconds`
to the 45 s deadline, `tool_latency_seconds` to the 10 s per-call deadline, `transcription_latency_seconds` to the 20
s deadline, `vision_latency_seconds` to the 30 s one, `tts_latency_seconds` to the 120 s deadline, `web_fetch_latency_seconds` to
the 10 s `web.fetch_timeout_sec` deadline and `llm_first_token_seconds` to the 30 s first-chunk deadline of a
stream, `mcp_tool_latency_seconds` to the 10 s default `call_timeout_sec`, `management_latency_seconds` to the
same ten seconds a tool call's request is bounded by, and `memory_search_top_score` to 1.0, the whole cosine range. `media_received_total`'s series exist at zero before the first message, and the `unknown` one stays zero,
because a message this build cannot read at all — a service message, an image Telegram sent no file for — is dropped
as non-text without being counted as media.

Every label value is a fixed enum:

- `tg_messages_received_total{status="accepted|filtered"}` and `tg_messages_sent_total{status="ok|error|dropped"}`;
- `llm_requests_total{status="ok|unavailable|timeout|rate_limited|invalid_response"}`;
- `llm_provider_requests_total{provider,status="ok|fallthrough|quota|error"}`, `llm_provider_tokens_total{provider}`
  and `llm_provider_skipped_total{provider,reason="daily_cap"}` — the provider label is the configured `name`
  (`[a-z0-9-]`, at most 32 characters), the one configured label in the set; an api_key, an endpoint and a model are
  never labels;
- `media_received_total{kind="voice|photo|sticker|video_note|video|document|unknown",status="accepted|dropped"}` and
  `transcription_requests_total{status="ok|error|timeout"}`, `vision_requests_total{status="ok|error|timeout"}`,
  `tts_requests_total{status="ok|error|timeout"}`, `web_fetch_total{status="ok|rejected|error|timeout"}` and
  `web_items_total{status="stored|duplicate|error"}`;
- `tool_calls_total{tool="list_chats|view_messages_around|search_messages|search_chats|react_with_emoji|remember_note|search_notes|take_photo|record_audio|find_tools|mcp|management|unknown",status="ok|refused|error"}`
- `tool_scope_refused_total{tool="list_chats|view_messages_around|search_messages|search_chats|react_with_emoji|remember_note|search_notes|take_photo|record_audio|find_tools|mcp|management|unknown"}`
  — the tool label is the registry's own enum, plus Brain's `find_tools` metatool, never a name, an argument or a result
  the model wrote;
- `tool_lookup_total{status="ok|empty|fallback"}` — one retrieval lookup by what its ranking produced; the intent, the
  mood and the query text never become a label;
- `management_ops_total{op="add_contact|delete_contacts|import_contacts|block|unblock|set_username|set_bio|set_profile_photo|upload_media|download_media",status="applied|refused|denied|failed"}`,
  `message_ops_total{op="pin_message|delete_messages|edit_message_text|forward_messages|send_message",status="applied|refused|denied|failed"}`
  and `group_ops_total{op="join_chat|leave_chat|create_basic_group_chat|create_supergroup_chat|set_chat_member_status",status="applied|refused|denied|failed"}`
  with `management_latency_seconds{op}` spanning all three — the one owner-command path, its account operations (the two
  file transfers included), a chat's messages, and the Groups phase's five — the account's memberships and a member's
  status — as three families, by the operation's bounded label and answer; its target's id, a chat's title and the command's arguments never become a label, and
  `group_membership_changes_total`, `permission_denied_total`, `flood_wait_total`, `confirmation_expiry_total` and
  `media_transfer_bytes{direction="upload|download"}` carry none but their own bounded direction;
- `brain_messages_dropped_total{reason="lane_full|inflight"}`;
- `recall_gate_total{status="searched|skipped"}` — one burst's decision to embed and search the recall query or to
  skip both; the message and its chat never become a label;
- `query_rewrite_total{status="ok|fallback|skipped"}` — one recall query's rewrite outcome; the query, the rewrite
  and the answer never become a label;
- `rerank_requests_total{status="ok|disabled|error"}` — one recall rerank stage: a reorder, no call because the endpoint
  is unset or fewer than two candidates, or a failed call; the query, the candidates and their scores never become a
  label;
- `mood_proposals_total{outcome="applied|unanswered|invalid|unstored|cancelled"}` and
  `activity_state_total{state="sleeping|idle|chatting"}`;
- `attitude_updates_total{label="stranger|neutral|friendly|close|hostile"}` and
  `attitude_proposals_total{outcome="applied|unanswered|invalid|unstored|cancelled"}` — a contact's standing by the
  label it left and by what became of the reply's proposal; no chat label;
- `proactive_suppressed_total{reason="disabled|quiet_hours|cooldown|daily_budget|activity|duplicate|resource"}`;
- `turn_deferred_total{status="scheduled|resumed|superseded|expired|failed"}` and
  `config_reload_total{result="applied|restart_only|unchanged|invalid"}`;
- `reply_chunks_total{status="ok|fallback|cancelled"}`.


Health timestamps are Unix seconds and use `0` before the first event. Status labels are fixed enums; the one
configured label is the provider name, bounded by the config's `[a-z0-9-]` rule, and chat and user ids never become
labels.

`tg_messages_sent_total{status}` counts a message a command asks for — a text, a photo or a voice note — once per
send: `dropped` when the channel itself did not send it (not authorised, unsendable, a limiter's gate, no client),
`error` when Telegram refused the `sendMessage` outright — a `403`, a `400` or a `429` alike, a 429 being
`flood_wait_total`'s as well — or when its outcome arrived failed, and `ok` when it was delivered; a typing indicator,
a reaction or a read receipt is never counted.

`llm_requests_total{status}` counts every chat completion once — one increment per `ILLMClient::generate` call, the
client's retries included — `ok`, or the error code it failed with (`unavailable`,
`timeout`, `rate_limited`, `invalid_response`; the same word as the `brain: llm failed` log line). A tool turn is one
message with several completions, so one reply can move that counter by more than one; `llm_tool_rounds` is how many
generations it took — `1` is a plain reply, and a turn in the `+Inf` bucket reached `llm.tools.max_rounds` without
writing one. A fallback reply is therefore a `tg_messages_sent_total{status="ok"}` **and** an
`llm_requests_total{status!="ok"}`: the sent counter alone cannot tell a generated answer from the canned one.
`llm_health_last_ok_timestamp_seconds` is outside the Compose health check — a failed generation degrades to the
fallback reply, and an unreachable model must not restart the bot — and it is the model condition `/ready` waits on:
until one completion has succeeded since the start the bot is not ready, and a later failure never takes that back.

`llm_provider_requests_total{provider,status}` counts every ordered provider an `ILLMClient::generate` or `embed` reached:
`ok` when that provider answered, `fallthrough` when its failure moved the same request to the next entry, `quota` when
its daily cap skipped it before an attempt, and `error` when it ended the call — a terminal 400/401/403 or the last
provider's retryable failure. The client's retries stay inside one provider and move this family once.
`llm_provider_tokens_total{provider}` adds the prompt and completion tokens a successful chat call reported, or an
embedding call's prompt tokens as embedding tokens; a response without the usage block adds zero. A cap skip is also
`llm_provider_skipped_total{provider,reason="daily_cap"}`, so a dashboard can separate "over budget" from "the server
failed". The labels are the configured provider name and the fixed reason or status and nothing else; a key, endpoint,
model, prompt or answer never becomes a label.

`memory_save_total`, `memory_read_total` and `memory_delete_total` count conversation-store calls by outcome
(`status="ok|error"`), and `sqlite_errors_total{kind="busy|schema|query"}` counts SQLite refusals. A failed write is
one `Error` line and one counter and never drops a reply; a database that cannot be opened or migrated fails the
start with exit `3` instead of running without memory ([Memory § Failures](MEMORY.md#failures)).

`embedding_requests_total{status}` counts embedding calls (`ok`, `error`, or `dimension_mismatch` for a server whose
vector size is not the resolved embedding provider's configured dimension); `memory_search_latency_seconds` is the bounded store search alone and
`memory_search_hits` is a histogram of the hits one successful search returned. None of them can fail a reply: a
missed embedding or search lowers the answer's recall and is one `Warn` ([Memory § Recall](MEMORY.md#recall)).
`recall_gate_total{status}` counts one gate decision per burst: `searched` when the last message carries at least four
letters or digits after trimming, `skipped` when it does not, in which case no embedding or search runs and the reply
goes out without the excerpt section. `query_rewrite_total{status}` counts one recall query's rewrite outcome:
`ok` when a short follow-up's standalone query was accepted, `fallback` when the rewrite failed or its answer was
refused and the raw query is embedded, `skipped` when no rewrite ran; the query, the rewrite and the answer are never
a log field or a label. `memory_search_top_score` is a histogram of the best hit's cosine similarity on
a successful search with at least one hit; a failed or empty search reports none. `rerank_requests_total{status}`
counts every recall rerank stage once — `ok` for a reordered top 16, `disabled` when no call ran (the endpoint is
unset or there are fewer than two candidates), and `error` for a failed call, one `Warn` left with cosine order;
`rerank_latency_seconds` times the call alone, so the cosine search and the top-score histogram stay their own. No
query, candidate, score, message text, chat or user id becomes a label.

`facts_written_total` counts the facts the extraction stored, one increment each; `facts_rejected_total` counts the
extractions that stored nothing — a call that failed or an answer the schema refused — so a model that answers the
extraction badly is visible without the log; `facts_used_total` counts the facts that reached a reply prompt, after the
section's cut, so a floor set too high or a budget too small shows as a counter that stays flat while the store fills.
None is labelled: a fact's chat and key stay out of the metric set, and the reply's `llm_requests_total` and
`llm_generation_latency_seconds` do not include the extra call ([Memory § Facts](MEMORY.md#facts)).

`history_import_records_total{status}` counts the export's records by what became of them — `imported` (the store holds
its row now), `skipped` (a service message, or a media message with no text) or `quarantined` (malformed, logged with
its record key and reason and left out) — and `history_import_batches_total` counts the committed batches of 500, one
transaction and its cursor each. They exist only while an import runs, which is a command before the channel
starts, so the counters of the current process answer "what did this run do" and nothing more.

`personality_profile_load_total{version}` counts the reply prompts by the approved profile version they were built on,
`0` being the fallback `llm.system_prompt` with no examples; the label is the version number, a small integer rather
than an id, and a series appears only for a version a reply actually used. `personality_redaction_total` counts the
items the redactor removed — before an approval reached the table and again before a stored profile reached the
prompt — never their text. The gauges name the profile the reply path holds at the moment of the scrape:
`personality_version` (`0` until a profile is loaded), `personality_examples` and
`personality_approved_timestamp_seconds` (the row's own approval instant, `0` with none)
([Memory § Personality](MEMORY.md#personality)).

`transcription_requests_total{status}` counts the hearing path's one network call — the transcription of an accepted
voice note, reported by `SpeechTranscriber` — by what became of it: `ok`, `error` (no HTTP response, a non-2xx status,
or a body the client could not
read) or `timeout` (the adapter's 20-second deadline, which is not retried). `transcription_latency_seconds` is the
call's
own time, the adapter's single retry included. A cache hit makes no call and moves neither series, and a failed
transcription leaves no reply behind — the note is simply not answered — which is why these two are how an unavailable
or a slow speech service is noticed at all. Neither carries the note, its path or its text.

`llm_first_token_seconds` is the time from the start of a streamed completion to its first text — the wait a streamed
reply saves — observed once by the caller that streamed, on its own clock; a stream that failed before any text reports
nothing here. `reply_stream_failures_total` counts the streamed replies that failed, whatever code they failed with —
a deadline, a broken stream or a refused answer, before or after their first piece. The caller that moves both is the
turn's live delivery, and `reply_chunks_total{status}` counts what it published: `ok` once per piece of a reply,
`fallback` once for the fixed text a stream that failed before its first piece leaves, and `cancelled` once for a
delivery that shutdown ended, whatever it had already sent ([EVENT_FLOW § A reply sent while it is
written](EVENT_FLOW.md#a-reply-sent-while-it-is-written)). A reply sent whole because `brain.live_reply` is off moves
none of the three: it is `tg_messages_sent_total{status="ok"}` and nothing more.

`vision_requests_total{status}` counts the seeing path's one network call — the description of an accepted image
through the reply server's vision projector, reported by `LlamaDescriber` — by what became of it: `ok`, `error` (no
HTTP response, a non-2xx status, or a body the client could not read) or `timeout` (the adapter's 30-second deadline,
which is not retried). `vision_latency_seconds` is the call's own time, the adapter's single retry included. A cache
hit makes no call and moves neither series: the same sticker anywhere is described once. Neither carries the image, its
path, the prompt or the description.

`tts_requests_total{status}` counts the speech path's one network call — the synthesis of a voice note at the Piper
service, reported by `WyomingTtsClient` — by what became of it: `ok`, `error` (no connection, a frame the client could
not read, the service's error event, audio of a shape it does not take, or a container that failed its check) or
`timeout` (the adapter's 120-second deadline, which is not retried). `tts_latency_seconds` is the request's own time,
the connection, the speech and the encoding included. A request refused before any connection moves neither series.
Neither carries the text or a byte of the audio ([LLM § Speech](LLM.md#speech-the-synthesizer)).

`tts_cache_hits_total` counts the requests answered from the speech cache — a note the client synthesized before,
under the same engine, version, voice, speed and text — and `tts_cache_bytes` is the bytes its directory
(`voice.cache_dir`) holds: read when the process starts, so it counts what a previous run kept, and set again after
every note the cache keeps, evicts or drops. A hit is no synthesis: it moves this counter alone. A cache that cannot
take its part is one `Warn` under `tts_cache_error` (910) and a note synthesized uncached — never a failed reply and
never a retry.

`web_fetch_total{status}` counts every fetch the web source answered, by what became of it: `ok` is at least one
document, `rejected` a page the address rule, a redirect off HTTPS, a non-public address at connect or one of the two
caps refused whole (`WEB_CONTENT_REJECTED`, `web_content_rejected`; the refusal at connect names the host and the reason
`a non-public address`), `error` a fetch with no usable answer — no response, a status outside 2xx, a redirect chain
that would not end (`WEB_FETCH_FAIL`) — and `timeout` one the `web.fetch_timeout_sec` deadline ended. An address refused
before any request is counted too, and moves no latency; the refusal at connect comes after a request, and observes one.
`web_fetch_latency_seconds` is a fetch's whole time, redirects included, for every call that reached the transport, and
`web_bytes` the body bytes the process read from the web, by the size of each 2xx answer it took.
`web_items_total{status}` counts every document the feed poll offered the store: `stored` is a new row and a published
`WebContentEvent`, `duplicate` a repeat the dedup window (`web.dedup_minutes`) or an unchanged excerpt refused — nothing
written, nothing published — and `error` a store refusal, after which the poll goes on at its next interval
(`WEB_DOCUMENT_UNSTORED`). Nothing is retried, and no series carries an address, a title or a line of a page
([EVENT_FLOW § A web document](EVENT_FLOW.md#a-web-document)). The turn's chunk search has its own pair:
`web_search_latency_seconds` is the store search alone over the newest 2,000 embedded chunks — the query embedding is
Recall's, so the search reports none of its own — and `web_search_hits` a histogram of the chunks one successful search
returned, zero being the turn that is shown the newest documents instead ([Memory § Prompt](MEMORY.md#prompt)). The
poll's chunk embeddings are `embedding_requests_total` calls like any other; a failed one is one `WEB_CHUNK_UNEMBEDDED`
`Warn` naming the chunk's place and the code.

`image_generation_total{status}` counts every picture request the image generator answered, by what became of it:
`ok` is a picture, `job_fail` a job that yielded none — a template refused or unreadable, a submission refused or
unanswered, a job ComfyUI reported failed, a file that could not be written — `output_invalid` a finished job whose
output was not taken, and `timeout` a job past its ten-minute deadline, in the queue or after its submission
([LLM § Drawing: the image generator](LLM.md#drawing-the-image-generator)). `image_job_latency_seconds` is each
request's whole time, the wait for its turn included, and `image_job_queue_depth` the requests waiting for that turn.
`generated_media_bytes{kind}` is the generated media sent into a chat, in bytes — `image` for a photo, `audio` for a
voice note — moved by the channel when a send's outcome confirms the medium is in the chat, never by the generator or
the synthesizer, and by the size the command was validated at; a photo or a note that was refused or that failed to send
moves nothing. It is served at zero until the first one is delivered
([EVENT_FLOW § 5](EVENT_FLOW.md#5-the-channel-publishes-what-was-sent)). None of the image families carries a prompt, a
workflow, a chat id or the bytes.

`media_received_total{kind,status}` counts every message that carried a medium of a kind the channel names: `kind` is
that medium (`voice`, `photo`, `sticker`, `video_note`, `video`, `document`) and `status` is what the filter did with
it — `accepted`, the husband's voice note inside the caps with a transcriber configured (`RULE-CHAT-13`) or an image
of his inside the image cap with vision on (`RULE-CHAT-14`), or `dropped`, for one of the reasons its own `Debug`
line names. It answers "how much media arrived, and how much of it was answered" without a
file id, a path, a size or a duration in a label. Every series exists at zero before the first message, so a dashboard
does not come alive one kind at a time; the `unknown` series stays at zero in this build, because a message this
build cannot read at all — a service message, an image Telegram sent no file for — is dropped as non-text without
being counted as media, and a kind core names but no phase reads (`video`, `document`) is counted under that kind.

`tool_calls_total{tool,status}` counts every tool call: `ok` is an answer, `refused` a result the model reads and
corrects from (a reaction the chat does not offer, an argument the schema does not name), `error` a code the executor
answered (an unknown name, arguments that are not a JSON object, the 10 s deadline, a failed query);
`tool_latency_seconds{tool}` is the same call's time, from the argument gate to the answer. `tool` is the registry's own
enum — one value per tool the build ships, `mcp` for every tool an MCP server contributes, `management` for every
owner-command tool (their operation is `management_ops_total`'s label), plus `find_tools`, Brain's own metatool, plus
`unknown` for a name nobody serves — never the name, an argument or a result the model wrote, and a
call is one `Debug` line (`Error` when it failed) with its `trace_id`, its label and its status. A metatool call is the
one exception to "the executor ran it": Brain answers `find_tools` itself and reports it under its own label.

`tool_scope_refused_total{tool}` counts the calls the scope guard refused before any provider ran: an argument named
a chat or a user outside the turn's own on a read tool — `chat_id` or `user_id`, the two names a read tool uses for its
target — answered `invalid_operation` and one `Warn` naming the trace, the tool, the key and the code, never the value.
The twenty management tools are the owner-command gate's caller and are checked there, so the read-scope guard skips
their family. The call is one `refused` in `tool_calls_total` as well; the two families answer different questions —
how often the guard fired, and how the call ended.

`tool_lookup_total{status}` counts the retrieval lookups — `ok` a ranking that named a tool, `empty` one that named
none, `fallback` an index that could not be built — and both non-`ok` statuses leave the whole catalog exposed. One
`Debug` line names the trace, the found tool names, the count and the status, and a lookup that could not rank is one
`Warn` too. The intent, the mood, the query text and the tools' content never reach a label or a line.

`mcp_tools_discovered` is the MCP tools in the catalog now, updated after every merge that changes it, and
`mcp_tools_rejected_total{reason}` counts the listed MCP tools the catalog refused: `name` a name that normalizes to
nothing, exceeds 64 characters or collides with an existing route; `schema` an input schema outside the safe subset or
over 2 KiB; `bound` a tool past 16 per server, 32 MCP tools or 64 in the catalog. The server and tool names are log
fields only, and no argument, result, header or env value reaches a label; the calls themselves are
`mcp_tool_calls_total{status}` and `mcp_tool_latency_seconds` above.

`bus_handler_failures_total` counts an event-bus handler exception: the event was lost, and the same moment is one
`app: bus handler error` `Error` naming the exception. Neither the event, the handler nor its payload is a label.

`active_chats` is the number of distinct chats with an accepted message in the last 24 hours of this process. The
channel reports each accepted chat; the ids are held in memory only for that window and pruned again at each scrape, so
the series is one unlabelled gauge and no chat or user id ever reaches a label. A restart begins the window again.

`storage_size_bytes` is the conversation database's file plus its WAL, sampled every minute by the app's storage
sampler from the paths the config names; `backup_last_success_timestamp_seconds` is the write time of the newest
verified file in `backups/` beside it (`0` before the first night). The dashboard's Backup age panel subtracts it from
`time()`; neither gauge carries a path or a filename. The sampler opens no store and publishes no event, so it is one
more cancelled and joined coroutine, not a third database connection.

`config_reload_total{result}` counts the attempts to apply an edited configuration file: `applied` (a reloadable key
was swapped), `restart_only` (the file was valid but every changed key needs a restart), `unchanged` (the file was
rewritten and nothing in it changed) and `invalid` (the replacement failed validation, so the running configuration
stayed). `config_watch_ready` is 1 only while a watch runs — a mount or a host where none can be made reads 0, and
every setting is restart-only there — `config_watch_changes_total` counts the changes it reported since the process
started, and `config_watch_last_change_timestamp_seconds` is the instant of the last one (`0` before the first). A
refused replacement is also one `Error` with `config_reload_failed` naming the rule that broke, and a restart-only key
is one `Info` naming it — never a value ([§ Live reload](#live-reload)).

`mood_updates_total{label}` counts the applied mood updates by the label they left — `sad`, `neutral` or `happy`, the
only part of a state that becomes a label — plus `error` for a model proposal the reply rule refused before the engine
saw it, and `mood_state_load_total` the reads of a chat's mood state, the load inside an update included. The state
itself is on the gauges: `mood_valence`, `mood_arousal` and `mood_energy` are the state the last reply loaded or
updated, and `mood_label{mood="sad|neutral|happy"}` is 1 for the band it is in and 0 for the others — no chat label,
because the bot serves one conversation. `mood_proposals_total{outcome}` answers why a reply's proposal did or did not
become an update: `applied`, `unanswered` (the call failed), `invalid` (the answer the schema or its bounds refused),
`unstored` (the store refused the write) or `cancelled` (a stop ended the call). None of them carries a chat id or a
component: the engine's one `Debug` line has the label and the three components, and neither the message text nor the
proposal's answer is logged ([Memory § Mood](MEMORY.md#mood)).

`proactive_attempts_total` counts the ticks that asked the policy — one a minute while the bot runs — and
`proactive_suppressed_total{reason}` counts what did not become a message: the policy's four bounds — `disabled`
(`proactive.enabled` is false), `quiet_hours` (the local clock is inside `quiet_hours.start`–`end`, or the host's zone
could not be read at all), `cooldown` (the chat's last intent is inside `proactive.cooldown_hours`), `daily_budget`
(the chat has used `proactive.daily_budget` for its local calendar day) — and the three gates the turn's first stage
meets on the way to a message: `activity` (the chat is `chatting` — his newest message is younger than
`presence.chatting_window_min`, ten minutes by default — so the next word is the reply path's), `duplicate` (the
generated text would repeat her own last message) and `resource` (the model could not answer, and an unrequested
message takes no fallback). `proactive_sent_total` counts what did reach the bus, so attempts minus sent
minus suppressed is what a bound refused or a shutdown cancelled. A suppressed occurrence is one `Debug` line with its
`trace_id`, the chat and the reason, an allowed tick is one `Info` naming the due time, and a sent one is one `Info`
with the trace — the generated text never reaches any of them. The bounds are the operator's (`proactive.*` and the
shared
`quiet_hours`), so no `RULE-*` line names them
([Event flow § The proactive turn](EVENT_FLOW.md#the-proactive-turn)).

`activity_state_total{state}` counts the answers of `brain::IActivityEngine`, the one verdict the gate and the policy
read: `sleeping` (inside `quiet_hours.start`–`end` local, or the host's zone could not be read at all), `chatting` (his
last message younger than `presence.chatting_window_min`) and `idle` (neither). The state is derived on every read — no
table, no persistence — and each answer is also one `Debug` line with the state and the chat; the message's text never
reaches either ([Event flow § The proactive turn](EVENT_FLOW.md#the-proactive-turn)).

`turn_deferred_total{status}` counts the stored deferred rows by what became of them: `scheduled` (the sleep gate wrote
one, per message of the sleeping burst), `resumed` (the tick published its turn), `superseded` (a newer message of the
chat made it stale), `expired` (older than `presence.deferred_max_age_hours`) and `failed` (the store refused a write, a
read or a delete). `deferred_turns_pending` is how many messages still wait, read after each tick, so `scheduled` minus
`resumed`, `superseded` and `expired` is what sleeps in the queue; deferral is off by default
(`presence.defer_replies`), so both series stay flat until an operator turns it on. A dropped row is one `Debug` line
with its trace, its chat and its due time, a resumed turn one `Info` naming the same three, and the message's text never
reaches either ([Event flow § The deferred turn](EVENT_FLOW.md#the-deferred-turn)).

`management_ops_total{op,status}`, `message_ops_total{op,status}` and `group_ops_total{op,status}` count the
owner-command path's answers, split by operation family: the account's own — contacts, the block list, the profile and the
two file transfers — a chat's messages, and the Groups phase's five — the account's memberships and a member's status — so
a dashboard reads how many deletes without a filter over operations that cannot delete anything. The statuses are the same four:
`applied` (the operation ran and Telegram took it), `refused` (the confirmation, the channel's throttle, the command's
chat scope or its own fields stopped it before anything ran), `denied` (the sender is not the owner) and `failed` (the
operation or its audit row failed). `management_latency_seconds{op}` spans all three families: the operation's own time,
from the audit claim to its answer, and a refused, denied or replayed call reports nothing there. A replay of a recorded
idempotency key moves no counter: the operation ran once, and its answer is the row's. `permission_denied_total` counts
the refusals for want of permission — a command from anybody but the owner, and a moderation the owner's own rule or the
chat's administration withholds — `flood_wait_total` the server's flood waits the channel honoured and
`confirmation_expiry_total` the nonces that lapsed unused — none carries an id, a text or a delay. A confirmation nobody repeats is never consumed, so an
expiry is counted when the next confirmation's opening sweeps the row, which is the moment it is observable at all.
`media_transfer_bytes{direction}` is the bytes one of the two file transfers moved — an upload's checked file, a
download's completed bytes — counted once per completed transfer and never by the file: its path, its kind and
Telegram's handle are in no label. A transfer is bounded before it moves: the file's declared kind picks the cap —
`media.max_file_bytes`, and `media.max_image_bytes` for an image — so a file over it is refused before the upload request
and before the download starts, and a refused or failed transfer moves nothing here. `group_membership_changes_total` is the one count of what the four memberships applied — a join, a leave, or a group or
a channel the account made — so a dashboard answers "how often did it change chats" without summing four series; a
refused, denied or replayed call moves nothing, and a member's status moves nothing either, because it changes who may
speak in a chat and not which chats the account is in. A join the chat's administration declines is a failed operation under
`permission_denied` (106) and counts as no membership. The claim, the confirmation's 300 s expiry and the audit row's columns are
[Memory § The management audit](MEMORY.md#the-management-audit).

`brain_waiting_chats` is how many batches wait for Brain's one attention lane — one per `(chat_id, trigger)`, so a burst
in one chat still reads `1`, and a proactive turn waiting behind an inbound one reads `2`.
`brain_messages_dropped_total{reason}` counts what the lane refused: `lane_full` (16 chats already wait and the sender
is not the husband) or `inflight` (32 messages are already held). Each drop is one `Warn` with the message's `trace_id`
and `chat_id`, and nothing is sent to that chat — no fallback, no "busy" text
([DOMAIN_RULES § Brain](DOMAIN_RULES.md#brain--in-which-order-conversations-are-answered)).

`/health` is liveness: it answers HTTP 200 while the process serves, and a dead model server, an empty session
directory, a migration that never ran or a lost Telegram connection never fails it — none of those ends the process,
so none of them may fail the question a restart policy asks. A deployment check that means "can this bot receive a
message" must therefore inspect both gauges:

```bash
curl -fsS http://127.0.0.1:9090/health \
  | grep -c -x -e 'tg_health_authorized 1' -e 'tg_health_connected 1' \
  | grep -qx 2
```

`/ready` is the other question — may this bot serve now — and it answers it whole, from state the run already holds
and with no probe of its own: the two gauges above, the graph's migration outcome (the graph reports that every
migration of this build ran once its stores are open, which is what a start that reached its first message implies;
a database that could not be migrated ends the start with exit `3` instead), and one successful completion since the
start. Its body is fixed text, every failing condition and nothing else:

```
not ready
telegram: the session is not authorized
telegram: the transport is not connected
storage: the schema is not migrated to this build
model: no completion has succeeded since the start
```

A ready run answers `ready`. The container health check stays on the two Telegram gauges rather than `/ready`,
deliberately: a bot nobody has written to yet has no successful completion, and flagging an idle bot unhealthy would
make that light wrong in the other direction — [DEPLOYMENT § Health check](DEPLOYMENT.md#health-check).

An authorized cached session can still be stuck in `connecting` when Telegram is blocked. `tg_health_connected` turns on
only after TDLib reports `connectionStateReady`; if it does not arrive within `telegram.connect_timeout_sec`, the
channel terminates with exit `2` and an operator action in the log.

The endpoint is unauthenticated. Keep `metrics_bind` on loopback unless a protected network needs scraping — the Compose
`observability` profile is that case: its Prometheus reaches the bot over `smlq-net`, which needs `metrics_bind` on
`0.0.0.0`, a port no flavour publishes outside `smlq-net`
([DOCKER § Observability profile](DOCKER.md#observability-profile)). To expose it from the development Compose
container, set `metrics_bind` to `0.0.0.0:9090`; `docker/compose.local.yml` publishes it only on `127.0.0.1:9090`.

## Startup and shutdown

`run_configured` starts in dependency order and stops in the reverse. Start: the logging sinks, the graph (telemetry,
the bus, the conversation store, the deferred queue, the trace writer, the channel, the root's channel-error
subscription, the model client and its tracing wrapper, the prompt source, the MCP client (only while `mcp.enabled`),
Brain's handlers, the proactive engine and the queue's tick, the turn intake, the writer, the retention and backup jobs
and the web poll), the reload watcher,
`--import-history`'s command, the writer's and Brain's subscriptions, the nightly cleanup, the nightly backup, the
queue's first read, the proactive tick and the web poll's first sleep, and the channel last. The tool executor starts
the MCP refresh thread with the graph it is built into (only while `mcp.enabled` built a client).

Shutdown is the order [runtime.cpp](../app/src/runtime.cpp) encodes and
[Domain boundaries § Semantics that shape the code](DOMAIN_BOUNDARIES.md#semantics-that-shape-the-code) explains:
`channel->stop_accepting()` → the proactive tick's cancellation, joined, so a
shutdown never opens with a new proactive message (Initiative is the one producer that writes without being asked) →
the deferred tick's, joined, so the turn its last pass published is served by a lane that still runs → the web
poll's, so no stored document is published after its readers stop → the **turn intake's `stop()`**, so no request is published after the turn handler's subscription is gone → Brain's
`stop()` (which joins its lane and delivers what it published on the way out) → the tool executor's `stop()`, which
joins the MCP refresh thread and cancels and joins every photo job a turn left running, the last publisher of a photo or
voice command → the MCP client's `stop()`, which terminates and reaps every stdio child after the refresh thread can no
longer list; nothing is called after it → the trace writer → the reload thread → the bus's `drain()` → `channel->stop()`
→ the writer's subscriptions → the retention coroutine, the backup job and the storage sampler → the start guard → one
last `drain()` and the channel-error subscription. A stop that ran in another order would leave a
publisher working after its consumer was gone.

## Live reload

`run_configured` starts a second long-lived thread — one per run, after the graph is built and stopped just after
Brain's handlers, before the bus drains — when its host named the file the run was configured from
(`RunOptions::config_path`, which `app::run` fills from `--config`/`SMLQ_CONFIG_PATH`/`./config.json`). The thread
watches that file's **name** through `platform::FileWatch`: on POSIX it drains the directory's inotify queue, a record
per event, while on Windows it polls the name's own size and last-write time every 50 ms and answers the transitions
it saw — either way an editor that writes a temporary file and renames it over the config is seen as a change of the
name rather than the end of the watch, and the watcher re-reads only after a 250 ms quiet window: an edit is applied
within half a second, and an editor's several filesystem records are one reload. A run whose host named no file has no
watcher and every setting is restart-only, which is the one `Info` the start logs.

A replacement is accepted only through the same `core::load_config_file` and validation the start-up ran. What is
reloadable is [CONFIGURATION § What a reload applies](CONFIGURATION.md#what-a-reload-applies) — `llm.system_prompt`
through the prompt source, and `logging.level` through the logger's one level setter, applied after the line that names
the change so that line is still written; everything else is refused with one `Info` naming the key while the running
value stays, because a setting with no safe apply path must not look applied. The thread is joined on shutdown, so no
reload writes the prompt source while the teardown runs, and a watch that cannot be made at all is one `Error` and no
thread — the run goes on, restart-only.

See [Configuration](CONFIGURATION.md) for all settings and [Deployment](DEPLOYMENT.md) for the Compose health-check
policy.
