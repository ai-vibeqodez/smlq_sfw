# CLI and process

Every flag of `app::run`, the four exit codes, and what a start-up or a shutdown makes observable. The metadata behind
`--version` has one origin, a command runs before the channel, and a refusal is a code plus one record — never a value.

Anything here that names an exit code runs the installed `dist/<preset>/bin/smlq_sfw`; only a real account and real
TDLib show the exit-2 family, so those legs are an operator checklist.

**Sources:** [RUNTIME § Command line](../RUNTIME.md#command-line), [§ Exit codes](../RUNTIME.md#exit-codes),
[§ Startup and shutdown](../RUNTIME.md#startup-and-shutdown), [§ Turn traces](../RUNTIME.md#turn-traces),
[§ Health endpoint](../RUNTIME.md#health-endpoint), [§ Live reload](../RUNTIME.md#live-reload),
[CONFIGURATION § How the file is read](../CONFIGURATION.md#how-the-file-is-read),
[LOCAL § From source, on the host](../LOCAL.md#from-source-on-the-host),
[LOCAL § Test double for HTTP services](../LOCAL.md#test-double-for-http-services),
[DEPLOYMENT § Ways to run](../DEPLOYMENT.md#ways-to-run), [§ Health check](../DEPLOYMENT.md#health-check),
[DOCKER § Development and production Compose](../DOCKER.md#development-and-production-compose),
[§ Observability profile](../DOCKER.md#observability-profile)

## Fixtures

`cfg/ok.json` is the config every case below starts from, changed only where the case says so:
`"extends": "config.base.json"` beside a copy of `app/config.base.json`, `telegram.api_id=1`,
`telegram.api_hash=<32 hex characters>`, `telegram.husband_user_id=1`, `telegram.tdlib_db_path=data/tdlib_db`,
`storage.path=data/e2e.sqlite3`, `logging.file=data/e2e.log`, `llm.use_mock=true`,
`http_mock.endpoint=http://127.0.0.1:8080`, `metrics_bind=127.0.0.1:9090`. The double answers the no-marker mapping.

### E2E-CLI-01 — `--version`, `-v`, `--help`, `-h` print and exit 0 in an empty directory with no credentials
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line),
  [LOCAL § From source, on the host](../LOCAL.md#from-source-on-the-host)
- **Setup:** an empty working directory — no `config.json`, no `SMLQ_CONFIG_PATH`, no session, no model server; the
  installed `dist/<preset>/bin/smlq_sfw` from `make build PRESET=<preset>`
- **Action:** run the binary once per form: `--version`, `-v`, `--help`, `-h`, and once through `make smoke PRESET=<preset>`
- **Assert:**
  - exit: `== 0` for each of the four forms and for `make smoke`
  - log: each run prints its text on stdout and holds no log record — the flags answer before `Logger::Init`
  - log: the directory holds no `smlq_sfw.log` and no session directory, which neither the logger nor TDLib was asked for

### E2E-CLI-02 — The `--version` text carries the same `version` and `revision` as the start-up `Info` record
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line)
- **Setup:** the binary from a checkout of one clean revision, plus a second build made after the runner modified a
  tracked file and staged it with `git add`; `cfg/ok.json` for the starting run
- **Action:** run `--version`, then start the binary with `--config cfg/ok.json` and read its start-up records; repeat
  both for the dirty build and for a build tree with no checkout
- **Assert:**
  - log: `--version` prints the version and a `revision=` token; the run's start-up `Info` record opens with the same
    two values
  - log: the `revision=` token equals the harness's own `git rev-parse --short HEAD`, with `-dirty` appended while
    tracked files differ from it
  - log: the checkout-less build prints `unknown` where the revision goes, and still exits 0
  - exit: `== 0` for the `--version` runs, which never read `cfg/ok.json`

### E2E-CLI-03 — A configuration error is on the console at `Critical` with exit 1 before the file sink is trusted
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § How the file is read](../CONFIGURATION.md#how-the-file-is-read),
  [RUNTIME § Exit codes](../RUNTIME.md#exit-codes), [RUNTIME § Startup and shutdown](../RUNTIME.md#startup-and-shutdown)
- **Setup:** `cfg/bad-creds.json` = `cfg/ok.json` with `telegram.api_id=-1`, which is not positive; `logging.file`
  stays at the writable `data/e2e.log`
- **Action:** start the binary with `--config cfg/bad-creds.json`
- **Assert:**
  - exit: `== 1`
  - log: one `Critical` record naming `telegram.api_id` on the console
  - log: no `data/e2e.log` file exists — the file sink was never opened for a run that did not start
  - health: no `/health` answers on `127.0.0.1:9090`, because the graph was never built

### E2E-CLI-04 — SIGINT and SIGTERM shut the run down cleanly with exit 0 and leave the last turn journalled
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Exit codes](../RUNTIME.md#exit-codes),
  [§ Startup and shutdown](../RUNTIME.md#startup-and-shutdown), [§ Turn traces](../RUNTIME.md#turn-traces)
- **Setup:** `cfg/ok.json`, the double on the no-marker mapping, the run's log file and database left in place after the run
- **Action:** once the start-up `Info` record appears, the husband sends one plain text message, waits for its reply,
  and the runner sends `SIGINT`; the same run is repeated with `SIGTERM`
- **Assert:**
  - exit: `== 0` for both signals, with the process gone on its own rather than killed by the runner
  - db: `turn_traces` holds a `model_turn` row for that turn's 16-char hex `trace_id` — the writer drained after
    Brain's lane was joined
  - reply: the message is answered before the shutdown, and nothing is sent afterwards
  - log: no record reports an unexpected exception

### E2E-CLI-05 — The exit-2 family: TDLib rejects the proxy or session, the channel ends on its own, Telegram stays unreachable
- **Tag:** [manual-live] · drive=telegram-live · source: [RUNTIME § Exit codes](../RUNTIME.md#exit-codes),
  [§ Health endpoint](../RUNTIME.md#health-endpoint), [CONFIGURATION § Keys](../CONFIGURATION.md#keys)
- **Setup:** the operator's own `app/config.local.json` over `cfg/ok.json`'s keys, logged in once; then one variant per
  cause: a `telegram.proxy` share link TDLib rejects, a session directory that no longer matches its key, a network
  that blocks Telegram so `connectionStateReady` never arrives within `telegram.connect_timeout_sec` and
  `telegram.connect_attempts`, and a connection that fails its receive iterations past `telegram.receive_failure_limit`
- **Action:** start the bot with `--config app/config.local.json` once per variant and let it fail on its own
- **Assert:**
  - exit: `== 2` for every variant — the channel terminated on its own, TDLib rejected the configured proxy or session,
    receive failures reached their limit, or Telegram stayed unreachable for the configured connection budget
  - health: `tg_health_connected 0` in `GET http://127.0.0.1:9090/health` while the state never reached ready
  - log: the run names an operator action, and no record carries the proxy secret, the phone number or the session key
- **Auto-blocked:** the seam is `channel_tg`'s real TDLib: no fake can reject a proxy or a session key, and only a
  blocked network keeps `connectionStateReady` from arriving, so the exit code needs an account and a host route.

### E2E-CLI-06 — What the fake client drives instead: receive failures past `telegram.receive_failure_limit` end the channel
- **Tag:** [auto-e2e] · drive=graph · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [RUNTIME § Startup and shutdown](../RUNTIME.md#startup-and-shutdown), [E2E scenarios § The drive surfaces](../E2E_SCENARIOS.md)
- **Setup:** the configured graph with the fake `ITdClient` and one answered husband message; `telegram.receive_failure_limit`
  left at its default `3`; the fake then answers every receive iteration with a failure
- **Action:** the fake fails three consecutive receive iterations
- **Assert:**
  - action: the fake client's request log holds no receive call after the third consecutive failure
  - reply: no `SendMessageCommand` is published once the channel has terminated
  - db: `turn_traces` holds the answered turn's `model_turn` row — the writer was drained before the process left
  - log: the captured records hold no message text and no credential value

### E2E-CLI-07 — Exit 3: a start-up resource the process cannot open
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Exit codes](../RUNTIME.md#exit-codes),
  [RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [DOCKER § Development and production Compose](../DOCKER.md#development-and-production-compose)
- **Setup:** `cfg/tdlib.json` = `cfg/ok.json` with `telegram.tdlib_db_path` pointing into a directory the process
  cannot write; `cfg/db-dir.json` with `storage.path` pointing at a path that cannot be opened as a database;
  `cfg/db-bad.json` with `storage.path` naming an existing file that is not the store's database
- **Action:** start the binary once per file with `--config` naming it
- **Assert:**
  - exit: `== 3` for all three — a start-up failure, not a configuration error
  - exit: `!= 1`, which is the code a rejected configuration file carries
  - log: no record carries the refused path as a value it accepted
  - reply: no message is ever answered, which is the run not starting on a memory it believed it opened

### E2E-CLI-08 — `--import-history` is a command before the channel: one summary record, twice writes nothing, unreadable path exit 1
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line),
  [§ Exit codes](../RUNTIME.md#exit-codes), [§ Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `cfg/ok.json`, a Telegram JSON export `cfg/export.json` the runner writes, the same file's unreadable copy
  `cfg/locked.json` (mode unreadable to the process), and a readable `cfg/not-an-export.json` the import fails on
- **Action:** run `--config cfg/ok.json --import-history cfg/export.json`, then the identical command again, then the
  flag with `cfg/locked.json`, then with `cfg/not-an-export.json`, then with the flag and no path
- **Assert:**
  - log: exactly one summary record per import run, carrying the source, the file hash, the imported, skipped and
    quarantined counts, the committed batches and the elapsed time
  - log: no record carries a message's text from the export
  - db: the second run's import leaves the rows the first run wrote exactly as they were — the file's content is its identity
  - exit: `== 1` for `cfg/locked.json`, and no `data/tdlib_db` directory exists, so the path was refused before TDLib
    or the channel existed
  - exit: `== 3` for `cfg/not-an-export.json`, with the bot never started; `== 1` for the flag with no path

### E2E-CLI-09 — `--approve-personality` prints one record and exits 0; a refused profile writes nothing
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line),
  [§ Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `cfg/ok.json`; `cfg/profile.json` — a JSON personality profile with a non-empty prompt under 8,192 bytes
  and at most thirty examples of at most 2,000 bytes, inside a 64 KiB file; `cfg/not-json.json` holding text that is not
  JSON; `cfg/toobig.json` past the documented bounds
- **Action:** run `--approve-personality cfg/profile.json` twice, then once each with `cfg/not-json.json` and `cfg/toobig.json`
- **Assert:**
  - exit: `== 0` for both approvals
  - log: one record `app: personality approved version=N examples=M redacted=R` per approval, the second run's `N` one
    greater than the first — appended as the next version
  - exit: `== 1` for `cfg/not-json.json` and for `cfg/toobig.json`
  - log: no further `personality approved` record after either refusal, and no record carries the persona or an example's text

### E2E-CLI-10 — `--limit` defaults to twenty turns and caps at 500, and `make traces` / `make trace` are its wrappers
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line),
  [§ Turn traces](../RUNTIME.md#turn-traces)
- **Setup:** `cfg/ok.json`; `storage.path` naming a database whose `turn_traces` holds rows for more than twenty
  distinct 16-char hex `trace_id` values, including `0000000000000001` and `0000000000000002`
- **Action:** run `--traces`, then `--traces --limit 5`, then `--traces --limit 500`, then `make traces` and
  `make trace TRACE=0000000000000001` for the same config
- **Assert:**
  - trace: `--traces` prints twenty turns with no `--limit`, `--limit 5` prints five, and `--limit 500` is the most the
    flag takes
  - trace: each printed turn is its aggregate line followed by that turn's per-step lines
  - trace: `make traces` prints what `--traces` prints and `make trace TRACE=0000000000000001` what
    `--trace 0000000000000001` prints, from the run's config file
  - exit: `== 0` for every one of the five commands
  - db: no new `turn_traces` row is written by any of them — the commands read the journal and never build the graph

### E2E-CLI-11 — A trace command's refusals: an unknown id, a malformed id or limit, a database that is not there
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line),
  [§ Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `cfg/ok.json` as in the trace case, its journal holding no row for `00000000000000ff`; a second config
  `cfg/nodb.json` whose `storage.path` names a database the process can neither find nor create
- **Action:** run `--trace 00000000000000ff`, then `--trace not-a-trace-id`, then `--traces --limit abc`, then
  `--traces` with `--config cfg/nodb.json`
- **Assert:**
  - trace: the well-formed id the journal does not know prints `no steps`
  - exit: `== 1` for `--trace not-a-trace-id` and for `--traces --limit abc`, which are not the documented shape
  - exit: `== 3` for `cfg/nodb.json` — a missing or unreadable database, not a shape error
  - log: none of the four runs opens a session directory or answers a message

### E2E-CLI-13 — `--eval-turn` runs one plain reply through the headless graph, with no Telegram and a temporary store
- **Tag:** [auto-e2e] · drive=process · source: [RUNTIME § Command line](../RUNTIME.md#command-line), [AI evals](../EVALS.md)
- **Setup:** the sandbox's `config.json` with `llm.use_mock=true` and the double's no-marker mapping `chat-completions-success.json`; a one-case JSON file naming the message `привет`; no Telegram session and no database in the sandbox
- **Action:** run the installed binary with `--config cfg.json --eval-turn case.json --temperature 0.0 --max-tokens 128`
- **Assert:**
  - exit: `== 0`, and stdout carries one `EVAL_TURN_RESULT` line whose reply is the double's plain `message.content`, whose tool call list, call-detail list and tool-result list are empty and whose state is `SEND`
  - action: the double's request log holds one plain-text completion, with no `response_format` and no `tools`; no TDLib session directory and no configured `storage.path` database exist after the run

### E2E-CLI-12 — The Compose entry points: the release image read-only with state on volumes, scraped on `0.0.0.0`
- **Tag:** [manual-live] · drive=telegram-live · source: [DOCKER § Development and production Compose](../DOCKER.md#development-and-production-compose),
  [§ Observability profile](../DOCKER.md#observability-profile), [DEPLOYMENT § Ways to run](../DEPLOYMENT.md#ways-to-run),
  [§ Health check](../DEPLOYMENT.md#health-check)
- **Setup:** `app/config.prod.json` copied from `app/config.prod.json.example` with real credentials, `metrics_bind`
  `0.0.0.0:9090` and `logging.file` on the state volume; `make prod-login` once, then `make prod`
- **Action:** the operator brings the stack up, logs in through the QR prompt, and inspects the bot container
- **Assert:**
  - health: `GET http://127.0.0.1:9090/health` answers both `tg_health_authorized 1` and `tg_health_connected 1`
  - db: `state.sqlite3` lives in `storage.path` on the `db_data` volume, and the session in `telegram.tdlib_db_path` on
    the `data` volume, while the container's own filesystem stays read-only except `/tmp`, `/var/run` and those mounts
  - log: stdout carries the run's records, since the service always logs to stdout and `logging.file` only adds the
    rotating file sink; `restart: always` brings the bot back after a non-zero exit
  - metrics: `up{job="smlq_sfw"} == 1` — Prometheus reaches the bot over `smlq-net`, a port no flavour publishes outside it
- **Auto-blocked:** the release image, a real Telegram login and the Compose network: no runner can complete the QR
  login or scrape a container, so this stays an operator checklist.
