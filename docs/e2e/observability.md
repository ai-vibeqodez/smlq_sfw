# Observability

Fifteen cases pin what the running bot says about itself: the `/health` gauge set, the `/ready` answer and the
deployment checks built on them, the `/metrics` label enums and histogram bounds, the log sinks, and the two rules that
keep content out of the journal and the records. `/health`, `/ready`, `/metrics`, the file sink and the trace commands
are only visible from a real process, so every case is `drive=process` except the one pass state no double can reach.

**Sources:** [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint),
[RUNTIME § Logging](../RUNTIME.md#logging), [RUNTIME § Turn traces](../RUNTIME.md#turn-traces),
[RUNTIME § Command line](../RUNTIME.md#command-line), [MEMORY § Schema](../MEMORY.md#schema),
[RULE-CONTENT-07 and -10](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
[RULE-MEMORY-02 and -05](../DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it), [DEPLOYMENT § Health check](../DEPLOYMENT.md#health-check).

### E2E-OBS-01 — /health answers 200 with the documented gauges, zeroed before the first event
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); fresh
  `storage.path` DB; `metrics_bind=127.0.0.1:9090`; the session directory empty, so nothing is authorized yet
- **Action:** the runner starts the binary and scrapes `GET http://127.0.0.1:9090/health` before any message arrives
- **Assert:**
  - health: the response is HTTP 200 — `/health` always returns HTTP 200
  - health: `tg_health_authorized 0`, `tg_health_connected 0` and `tg_health_uptime_seconds` are present
  - health: `tg_health_last_received_timestamp_seconds 0`, `tg_health_last_sent_timestamp_seconds 0` and `llm_health_last_ok_timestamp_seconds 0` — Unix seconds, `0` before the first event
  - health: the deployment pipeline `curl -fsS http://127.0.0.1:9090/health | grep -c -x -e 'tg_health_authorized 1' -e 'tg_health_connected 1' | grep -qx 2` reads both gauges and needs the count `2`, so here it does not pass

### E2E-OBS-02 — The Compose health check passes only when both channel gauges read 1
- **Tag:** [manual-live] · drive=telegram-live · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint),
  [DEPLOYMENT § Health check](../DEPLOYMENT.md#health-check)
- **Setup:** the container's own health check, the same pipeline as E2E-OBS-01 pointed at the service's `metrics_bind`,
  with its start period left wide enough for a QR login
- **Action:** the operator logs the bot in and runs the check against the running container
- **Assert:**
  - health: `tg_health_authorized 1` and `tg_health_connected 1` are both on the page
  - health: the pipeline of E2E-OBS-01 now counts `2` and passes — an authorized cached session stuck in `connecting` does not
  - health: `llm_health_last_ok_timestamp_seconds` is informational: the check does not read it, so an unreachable model never restarts the bot
- **Auto-blocked:** TDLib's `connectionStateReady` behind `tg_health_connected` comes from Telegram's servers; the
  WireMock double answers the completion and the embedding call only, so no mapping can drive either channel gauge to 1.

### E2E-OBS-03 — A fallback reply is a sent ok and an llm_requests not-ok, never one of the two
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint),
  [LOCAL § Test double](../LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json` (the double at `http://127.0.0.1:8080`); fresh DB;
  `metrics_bind=127.0.0.1:9090`; `brain.typos_enabled=false`; the double answers `500` on every call (`chat-completions-retry-500.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_500`, then the runner scrapes `GET http://127.0.0.1:9090/metrics`
- **Assert:**
  - metrics: `tg_messages_sent_total{status="ok"} += 1`
  - metrics: `llm_requests_total{status="unavailable"} += 1` and `llm_requests_total{status="ok"}` does not move — the sent counter alone cannot tell a generated answer from the canned one
  - reply: one outbound message, its text the fixed fallback
  - trace: the turn's `model_turn` step reads `status='fallback'`

### E2E-OBS-04 — Every status label is a fixed enum and no id ever becomes a label
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (the double at `http://127.0.0.1:8080`); fresh DB; `metrics_bind=127.0.0.1:9090`;
  the run's `telegram.husband_user_id` and the chat id are recorded by the runner before the scrape
- **Action:** the husband sends a text message whose last words are `LLM_TEST_500`, then the runner scrapes `GET http://127.0.0.1:9090/metrics`
- **Assert:**
  - metrics: `tg_messages_received_total` carries only `status="accepted"` or `status="filtered"`; `tg_messages_sent_total` only `ok`, `error` or `dropped`
  - metrics: `llm_requests_total` only `ok`, `unavailable`, `timeout`, `rate_limited` or `invalid_response`; `llm_provider_requests_total` only `ok`, `fallthrough`, `quota` or `error`; `llm_provider_skipped_total` only `reason="daily_cap"`; `brain_messages_dropped_total` only `lane_full` or `inflight`
  - metrics: `media_received_total` only `kind="voice|photo|sticker|video_note|video|document|unknown"` with `status="accepted|dropped"`
  - metrics: `tool_calls_total` only the build's own tool enum — one value per shipped tool, `find_tools` for Brain's metatool, plus `unknown` — with `ok`, `refused` or `error`
  - metrics: `tool_lookup_total` only `status="ok"`, `status="empty"` or `status="fallback"`
  - metrics: `media_transfer_bytes` only `direction="upload"` or `direction="download"`, and no file handle, path or size is a label
  - metrics: `group_ops_total` only `op="join_chat|leave_chat|create_basic_group_chat|create_supergroup_chat|set_chat_member_status"` with `status="applied|refused|denied|failed"`, and `group_membership_changes_total` is one bare count — no chat id and no title is a label
  - metrics: no label value anywhere in the text equals the run's chat id or `telegram.husband_user_id`
  - metrics: `active_chats` is `1` after the accepted message, while `bus_handler_failures_total` and `backup_last_success_timestamp_seconds` are `0` and `storage_size_bytes` is greater than zero — all four are bare series, the first storage sample included, with no label

### E2E-OBS-05 — Each histogram runs to the bound of its own path and no further
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (the double at `http://127.0.0.1:8080`); fresh DB; `metrics_bind=127.0.0.1:9090`;
  `media.transcription.endpoint` and `llm.tools.max_rounds` at their defaults; `chat-completions-success.json` answers one reply
- **Action:** the husband sends one text message carrying no `LLM_TEST_` marker, then the runner scrapes `GET http://127.0.0.1:9090/metrics`
- **Assert:**
  - metrics: `tg_message_processing_seconds`'s highest bucket bound is 60
  - metrics: `llm_generation_latency_seconds`'s highest bucket bound is 45 — the total deadline of one attempt
  - metrics: `tool_latency_seconds`'s highest bound is 10, `transcription_latency_seconds`'s is 20 and `vision_latency_seconds`'s is 30, wherever they appear — a text turn makes none of the three calls
  - metrics: `llm_first_token_seconds`'s highest bucket bound is 30 — the first-chunk deadline of a streamed reply, which no stage asks for in this build
  - metrics: no family exposes a bound above its own deadline

### E2E-OBS-06 — media_received_total's series exist at zero, and unknown stays zero
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (the double at `http://127.0.0.1:8080`, the *(none)* mapping
  `chat-completions-success.json`); fresh DB; `metrics_bind=127.0.0.1:9090`; no message sent before the first scrape
- **Action:** the runner scrapes `GET http://127.0.0.1:9090/metrics` at start, the husband then sends one markerless text, and the runner scrapes again
- **Assert:**
  - metrics: on the first scrape every `media_received_total{kind,status}` series is already present and reads `0`
  - metrics: on the second scrape `media_received_total{kind="unknown",status="accepted"}` and `media_received_total{kind="unknown",status="dropped"}` still read `0`
  - metrics: no `transcription_requests_total{status}` and no `vision_requests_total{status}` series moved — a text message makes no hearing call and no seeing call
  - metrics: no `media_received_total` series carries a file id, a path, a size or a duration in its labels

### E2E-OBS-07 — One text record per line, appended to and rotated, never truncated
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Logging](../RUNTIME.md#logging)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); fresh DB;
  `logging.file=data/smlq_sfw.log`, `logging.max_size_mb=1`, `logging.max_files=3`, 2 MiB of filler pre-written, and
  `metrics_bind=127.0.0.1:9090`; the markerless mapping `chat-completions-success.json`
- **Action:** the runner starts the binary and the husband sends one text message carrying no `LLM_TEST_` marker
- **Assert:**
  - log: every record is one text line carrying timestamp, thread id, level, source location and the message
  - log: the turn's records carry its `trace_id` in the message
  - log: the pre-written filler is found whole in `data/smlq_sfw.1.log` — the sink appends and rotates, never truncates
  - log: the run's own records are in `logging.file`, and no `data/smlq_sfw.4.log` exists while `logging.max_files=3`

### E2E-OBS-08 — An empty logging.file is console-only and never a failed start
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Logging](../RUNTIME.md#logging),
  [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); fresh DB;
  `metrics_bind=127.0.0.1:9090`; `logging.file=` (empty, so no path is named); no `smlq_sfw.log` in the working directory
- **Action:** the runner starts the binary with that config
- **Assert:**
  - log: no log file is created at the default path or anywhere else in the working directory
  - log: no file sink is opened, so no `Warn` is written for the sink decision — the empty path is the documented off
  - health: `GET http://127.0.0.1:9090/health` still answers HTTP 200: an empty path leaves the logger console-only, it is never a failed start
  - exit: the process stays up; the runner stops it with SIGINT and reads exit `0`

### E2E-OBS-09 — No secret reaches any record, and a proxy is named as server:port (kind)
- **Tag:** [auto-e2e] · drive=process · source: [RULE-CONTENT-07](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [RUNTIME § Logging](../RUNTIME.md#logging), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `app/config.local-wiremock.json` (the double at `http://127.0.0.1:8080`) with sentinel values in place of them: `telegram.api_hash` a 32-hex
  string, `telegram.phone` a full international number, `telegram.tdlib_db_key` an `openssl rand -hex 32` value,
  `telegram.proxy` a share link carrying its secret; `logging.file=data/smlq_sfw.log`; `logging.level=TRACE`
- **Action:** the runner starts the binary against a fresh session directory and stops it once the auth path has run
- **Assert:**
  - log: no record in `data/smlq_sfw.log` contains the `api_hash`, the `phone`, any `tdlib_db_key` byte or the proxy's secret
  - log: no record contains `tg://login?token=` — the link is validated against `^tg://login\?token=[A-Za-z0-9_-]+$` before it reaches the renderer or the log
  - log: where a record names the proxy at all it reads `server:port (kind)` and nothing else of the link
  - log: a rejected credential is named by kind, never by value
  - exit: the runner's SIGINT is a requested shutdown, exit `0`

### E2E-OBS-10 — A turn_traces row is metadata: no column holds a message, a reply, a prompt or a tool argument
- **Tag:** [auto-e2e] · drive=process · source: [RULE-CONTENT-10](../DOMAIN_RULES.md#content--what-may-be-sent-and-how-a-refusal-is-reported),
  [RUNTIME § Turn traces](../RUNTIME.md#turn-traces), [MEMORY § Schema](../MEMORY.md#schema), [LOCAL § Test double](../LOCAL.md#test-double-for-http-services)
- **Setup:** `app/config.local-wiremock.json` (the double at `http://127.0.0.1:8080`); fresh DB;
  `metrics_bind=127.0.0.1:9090`; `logging.level=TRACE`; the double answers `500` on every call (`chat-completions-retry-500.json`)
- **Action:** the husband sends a text message whose last words are `LLM_TEST_500`
- **Assert:**
  - db: `turn_traces`'s columns are exactly `trace_id`, `step_index`, `node_name`, `tokens_in`, `tokens_out`, `latency_ms`, `tool_calls`, `status` and `created_at`
  - db: the turn's row has `node_name='model_turn'`, `status='fallback'` and a `tool_calls` holding no name and no argument
  - db: the husband's text and the fallback text are in `conversation_messages.text` and in no column of `turn_traces`
  - log: no record of the run carries the message text, the reply prose or the prompt
  - metrics: `llm_requests_total{status="unavailable"} += 1` — the tracing wrapper changed nothing about the answer

### E2E-OBS-11 — The trace commands print the aggregate and the per-step breakdown, and read nothing else
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Turn traces](../RUNTIME.md#turn-traces),
  [RUNTIME § Command line](../RUNTIME.md#command-line)
- **Setup:** the DB of E2E-OBS-10's run, with the turn's 16-char hex `trace_id` read from its records; `--config
  app/config.local-wiremock.json` for both commands; `make traces` and `make trace TRACE=<id>` as the wrappers
- **Action:** the runner runs the installed binary with `--traces --limit 5`
- **Assert:**
  - trace: one aggregate line per turn, at most `--limit` of them, each `<trace_id> steps=<n> tokens=<in>/<out> ms=<n> tools=<names|-> errors=<n> at=<time>`
  - trace: under each aggregate the per-step lines read `<step_index> <node_name> <status> in=<tokens_in> out=<tokens_out> ms=<latency_ms> tools=-`
  - action: the double's `GET http://127.0.0.1:8080/__admin/requests` gains no request from the command — `--traces` never starts the graph
  - trace: `--trace <the turn's trace_id>` prints that turn's steps and no other turn, and a well-formed id the journal does not know prints `no steps`

### E2E-OBS-12 — The image generator's four families are served at zero before the first picture is asked for
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); a fresh DB;
  `metrics_bind=127.0.0.1:9090`; no message is sent and no picture is asked for
- **Action:** the runner scrapes `GET http://127.0.0.1:9090/metrics` once the run is up
- **Assert:**
  - metrics: `image_generation_total{status="ok"} 0`, and `0` as well for `status="job_fail"`, `status="output_invalid"`
    and `status="timeout"`
  - metrics: `image_job_latency_seconds_count 0`, its top bucket `le="600"`; `image_job_queue_depth 0`
  - metrics: `generated_media_bytes{kind="image"} 0`

### E2E-OBS-13 — The speech family is served at zero before the first voice note is asked for
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); a fresh DB;
  `metrics_bind=127.0.0.1:9090`; no message is sent and no voice note is asked for
- **Action:** the runner scrapes `GET http://127.0.0.1:9090/metrics` once the run is up
- **Assert:**
  - metrics: `tts_requests_total{status="ok"} 0`, and `0` as well for `status="error"` and `status="timeout"`
  - metrics: `tts_latency_seconds_count 0`, its top bucket `le="120"`

### E2E-OBS-14 — The speech cache's two series are served: no hit yet, and the bytes a previous run left
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `app/config.local-wiremock.json` (`llm.use_mock=true`, the double at `http://127.0.0.1:8080`); a fresh DB;
  `metrics_bind=127.0.0.1:9090`; `voice.cache_dir` a directory holding one 4 KiB file named as an entry is, as a
  previous run left it; no message is sent and no voice note is asked for
- **Action:** the runner starts the binary and scrapes `GET http://127.0.0.1:9090/metrics` once the run is up
- **Assert:**
  - metrics: `tts_cache_hits_total 0`
  - metrics: `tts_cache_bytes 4096` — the directory is read on start, so a previous run's note is counted before the first request

### E2E-OBS-15 — `/ready` is 503 with the failing conditions while `/health` is 200
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint),
  [DEPLOYMENT § Health check](../DEPLOYMENT.md#health-check)
- **Setup:** `metrics_bind=127.0.0.1:9090`, `telemetry_enabled=true`, a fresh DB, an empty session directory, no completion
- **Action:** the runner starts the binary, waits for the start-loop record, then scrapes `/ready` and `/health`
- **Assert:**
  - health: the response is HTTP 503 and its body opens with `not ready`
  - health: the body names `telegram: the session is not authorized` and `model: no completion has succeeded since the start`
  - health: the body names no `storage:` condition — every migration ran before the run reached its start loop
  - health: `GET http://127.0.0.1:9090/health` answers HTTP 200 on the same server — liveness is not readiness

## Notes

- **The fail-open half of RULE-CONTENT-10 has no E2E seam in this build.** The journal shares the conversation's SQLite
  file, so anything that breaks only the trace write — the writer's own connection or its bounded queue — has no
  documented input a runner can set: a database the process cannot open is a start-up failure, exit `3`
  ([RUNTIME § Exit codes](../RUNTIME.md#exit-codes)). That a failed trace write is one `Warn` and never changes a reply
  is pinned at unit level, the fail-open principle [RULE-MEMORY-02](../DOMAIN_RULES.md#memory--what-is-remembered-and-how-the-reply-uses-it) states.
- **The unnamed-kind half of the media rule needs `drive=graph`.** A message this build cannot read is dropped as non-text without being counted as media, which only a fake `ITdClient` injects; a graph run opens no socket, so this file asserts it through E2E-OBS-06.
