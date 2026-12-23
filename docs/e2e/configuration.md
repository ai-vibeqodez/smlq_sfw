# Configuration

Which file a run reads, what validation refuses, and what a live reload applies. A refusal names the setting and never
the value; a reload counts itself in `config_reload_total{result}`.

The validation cases need no model and no account. The reload cases run the installed binary against the WireMock
double, which is what shows the bot a config value actually took effect.

**Sources:** [CONFIGURATION § Files](../CONFIGURATION.md#files), [§ Keys](../CONFIGURATION.md#keys),
[§ Validation](../CONFIGURATION.md#validation), [§ How the file is read](../CONFIGURATION.md#how-the-file-is-read),
[§ What a reload applies](../CONFIGURATION.md#what-a-reload-applies), [§ Security rules](../CONFIGURATION.md#security-rules),
[RUNTIME § Health endpoint](../RUNTIME.md#health-endpoint), [RUNTIME § Live reload](../RUNTIME.md#live-reload),
[LOCAL § Test double for HTTP services](../LOCAL.md#test-double-for-http-services)

## Fixtures

`cfg/ok.json` is the start of every case below, and a case names only the keys it adds or changes on top of it:
`"extends": "config.base.json"` written beside a copy of `app/config.base.json`, `telegram.api_id=1`,
`telegram.api_hash=<32 hex characters>`, `telegram.husband_user_id=1`, `telegram.tdlib_db_path=data/tdlib_db`,
`storage.path=data/e2e.sqlite3`, `logging.file=data/e2e.log`, `logging.level=INFO`, `telemetry_enabled=true`,
`metrics_bind=127.0.0.1:9090`, `llm.use_mock=true`, `http_mock.endpoint=http://127.0.0.1:8080`.
It is passed as `--config`, so the run names its file and the reload watch starts. A case that expects a refusal keeps
every other key at these values, so the named key is the only difference.

### E2E-CONFIG-01 — The path is `--config`, then `SMLQ_CONFIG_PATH`, then `./config.json`; a run with no file aborts
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Validation](../CONFIGURATION.md#validation),
  [§ How the file is read](../CONFIGURATION.md#how-the-file-is-read), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** three copies of `cfg/ok.json` that differ only in `metrics_bind`: `cfg/a.json` on `127.0.0.1:9091`,
  `cfg/b.json` on `127.0.0.1:9092`, `cfg/c.json` on `127.0.0.1:9093`; a run directory holding `./config.json` = `cfg/c.json`
- **Action:** start `dist/<preset>/bin/smlq_sfw` four times in that directory: with `--config cfg/a.json` and
  `SMLQ_CONFIG_PATH=cfg/b.json`, then with the environment variable alone, then with neither, then in an empty directory
- **Assert:**
  - health: `/health` answers on `127.0.0.1:9091` only, and not on `9092` or `9093`, for the first run
  - health: the second run answers on `127.0.0.1:9092`, the third on `127.0.0.1:9093`
  - exit: `== 1` for the run in the empty directory
  - log: the empty-directory run's console holds one `Critical` record naming `telegram.api_id`, and its start is aborted

### E2E-CONFIG-02 — A file past the 1 MiB ceiling is a `config_read_fail` before it is read
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Files](../CONFIGURATION.md#files),
  [§ Validation](../CONFIGURATION.md#validation), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `cfg/big.json` = `cfg/ok.json` with filler appended to exactly 1 MiB + 1 byte (the ceiling is
  `core::kMaxConfigFileBytes`)
- **Action:** start the binary with `--config cfg/big.json`
- **Assert:**
  - exit: `== 1`
  - log: one `Critical` record carrying `config_read_fail`
  - log: no record carries any key or value from the file, which was never read
  - db: no `data/e2e.sqlite3` is created

### E2E-CONFIG-03 — `extends` resolves the base one level; the local template overrides the container paths
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Files](../CONFIGURATION.md#files),
  [§ How the file is read](../CONFIGURATION.md#how-the-file-is-read), [LOCAL § From source, on the host](../LOCAL.md#from-source-on-the-host)
- **Setup:** run A: `app/config.local.json` copied from `app/config.local.json.example` — which names
  `"extends": "config.base.json"`, `storage.path=data/state.sqlite3` and `telegram.tdlib_db_path=data/tdlib_db` — with
  `telegram.api_id=1`, `telegram.api_hash=<32 hex characters>`, `telegram.husband_user_id=1` filled in; the base is the
  tracked `app/config.base.json` beside it. Run B: `cfg/two-level.json`, whose named base names a base of its own
- **Action:** start the binary once per run with `--config` naming that file
- **Assert:**
  - db: run A's conversation database is the file `data/state.sqlite3`, not the base's `/var/lib/smlq/db/state.sqlite3`
  - health: run A answers on `127.0.0.1:9090` — the base's `metrics_bind`, which the mode file never names
  - log: run A holds no record carrying `config_invalid` or `config_read_fail`
  - exit: `== 1` for run B

### E2E-CONFIG-04 — An unknown key is refused by its dot path with `config_invalid`
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Files](../CONFIGURATION.md#files),
  [§ How the file is read](../CONFIGURATION.md#how-the-file-is-read)
- **Setup:** `cfg/typo.json` = `cfg/ok.json` with `telegram.nmae="x"` added inside the `telegram` section
- **Action:** start the binary with `--config cfg/typo.json`
- **Assert:**
  - exit: `== 1`
  - log: one `Critical` record carrying `unknown key 'telegram.nmae'` and `config_invalid`
  - log: no record carries the value `x`
  - db: no database is opened

### E2E-CONFIG-05 — A number out of its documented range is refused by name, never truncated or wrapped
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [§ Validation](../CONFIGURATION.md#validation)
- **Setup:** four files over `cfg/ok.json`, each changing one key: `telegram.auth_max_attempts=1.9`, the same key
  `=1e100`, the same key `=4294967297`, and `telegram.message_rate.burst=0` with `telegram.message_rate.refill_per_sec=1`
- **Action:** start the binary once per file with `--config` naming it
- **Assert:**
  - exit: `== 1` for all four runs
  - log: each run's one `Critical` record names the setting it refused — `telegram.auth_max_attempts` for the first
    three, `burst` for the fourth
  - log: no record carries `1.9`, `1e100` or `4294967297`
  - health: `/health` answers on no port for any of the four

### E2E-CONFIG-06 — An endpoint is refused for userinfo, query, fragment, whitespace, a control byte or a trailing slash
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [§ Validation](../CONFIGURATION.md#validation), [§ Security rules](../CONFIGURATION.md#security-rules)
- **Setup:** six files over `cfg/ok.json` each setting `http_mock.endpoint` to one rejected form of the double's address:
  `http://u:p@127.0.0.1:8080`, `http://127.0.0.1:8080?x=1`, `http://127.0.0.1:8080#f`,
  `http://127.0.0.1: 8080`, `http://127.0.0.1:8080` with a `0x01` byte appended, `http://127.0.0.1:8080/`;
  a seventh replaces `llm.providers` with one entry whose `endpoint` is `http://u:p@127.0.0.1:6969`
- **Action:** start the binary once per file with `--config` naming it, each of them also carrying `llm.use_mock=false`,
  so the rule is shown to hold for an address nothing in the run is switched to
- **Assert:**
  - exit: `== 1` for every run
  - log: each record names the key it refused — `http_mock.endpoint`, or `llm.providers[0].endpoint` for the seventh —
    and the run never starts
  - log: no record carries `u:p`, because the resolved configuration is logged and userinfo is refused for that reason

### E2E-CONFIG-07 — `metrics_bind` is `host:port` with a bracketed IPv6 host and a port in 1–65535; a busy port is exit 1
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [§ Validation](../CONFIGURATION.md#validation), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `cfg/bind-ok.json` = `cfg/ok.json` with `telemetry_enabled=false` and `metrics_bind=[::1]:9090`;
  `cfg/bind-bad-<n>.json` = `cfg/ok.json` with `telemetry_enabled=false` and `metrics_bind` set to `127.0.0.1:0`,
  `127.0.0.1:65536`, `127.0.0.1` and `::1:9090`; `cfg/bind-busy.json` = `cfg/ok.json` with `metrics_bind` on a port a
  holder process the runner starts first already listens on, telemetry left enabled
- **Action:** start the binary once per file, `cfg/bind-busy.json` while the holder is still up
- **Assert:**
  - exit: `== 0` for `cfg/bind-ok.json` after the runner's `SIGINT`; `== 1` for each of the four `cfg/bind-bad-<n>.json`
  - log: each bad run holds one `Critical` record naming `metrics_bind`, and the shape is refused with telemetry off
  - exit: `== 1` for `cfg/bind-busy.json` too — the inability to bind `metrics_bind`, not a shape failure

### E2E-CONFIG-08 — A refusal names the setting and never the value it was given
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [§ Validation](../CONFIGURATION.md#validation), [§ Security rules](../CONFIGURATION.md#security-rules)
- **Setup:** `cfg/phone.json` = `cfg/ok.json` with `telegram.phone="+05551234567"` — a leading zero, so the shape
  (`+` then 5–15 digits, the first not zero) is what fails
- **Action:** start the binary with `--config cfg/phone.json`, then read the run's log file and console capture
- **Assert:**
  - exit: `== 1`
  - log: one `Critical` record naming `telegram.phone`
  - log: no record at any level contains `05551234567`, in the console capture or in `data/e2e.log`

### E2E-CONFIG-09 — A reload applies `llm.system_prompt` and `logging.level`; the next turn is the new persona
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § What a reload applies](../CONFIGURATION.md#what-a-reload-applies),
  [RUNTIME § Live reload](../RUNTIME.md#live-reload), [§ Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `cfg/ok.json` with `llm.system_prompt="P1"`, the first `llm.providers` entry's `model="m1"`,
  `logging.level=INFO`, `brain.live_reply=false` (one message per reply) and the double answering the markerless completion
- **Action:** the husband sends one plain text message, then the runner rewrites `cfg/ok.json` changing
  `llm.system_prompt` to `"P2"` and `logging.level` to `DEBUG`, and sends a second message after the quiet window
- **Assert:**
  - action: `GET http://127.0.0.1:8080/__admin/requests` shows the second turn's completion opening its `system`
    message with `P2` where the first opened with `P1` (the persona, then the line that says who is speaking)
  - log: `data/e2e.log` holds records at `Debug` for the second turn and held none for the first
  - metrics: `config_reload_total{result="applied"} += 1`
  - metrics: `config_watch_ready == 1`; `config_watch_changes_total += 1`;
    `config_watch_last_change_timestamp_seconds > 0`

### E2E-CONFIG-10 — Every other key is restart-only: one `Info` names it, the running value stays
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § What a reload applies](../CONFIGURATION.md#what-a-reload-applies),
  [RUNTIME § Live reload](../RUNTIME.md#live-reload)
- **Setup:** `cfg/ok.json` with the first `llm.providers` entry's `model="m1"` and `brain.live_reply=false` (one
  message per reply); the double on the no-marker mapping
- **Action:** the husband sends one plain text message; the runner rewrites `cfg/ok.json` changing only that entry's
  `model` to `"m2"` and sends a second message; then it rewrites the file changing only `mcp.enabled` to `true`, and
  last rewrites it with content nothing in it changes, waiting out the quiet window after each
- **Assert:**
  - action: the second turn's completion still names `m1` as its `model` — the running value stayed
  - log: exactly one `Info` record naming `llm.providers`, exactly one naming `mcp.enabled`, and no `Error`
  - metrics: `config_reload_total{result="restart_only"} += 1` for each of the first two rewrites
  - metrics: `config_reload_total{result="unchanged"} += 1` for the rewrite that changed nothing
  - metrics: `config_reload_total{result="applied"}` unchanged across all three rewrites

### E2E-CONFIG-11 — A replacement that fails any rule changes nothing and is one `Error` with `config_reload_failed`
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § What a reload applies](../CONFIGURATION.md#what-a-reload-applies),
  [RUNTIME § Live reload](../RUNTIME.md#live-reload), [§ Health endpoint](../RUNTIME.md#health-endpoint)
- **Setup:** `cfg/ok.json` with `llm.system_prompt="P1"` and `brain.live_reply=false` (one message per reply), running and
  answering a reply; the replacement is that file
  with `telegram.nmae="x"` added — the unknown-key rule, one of the rules the replacement goes through
- **Action:** the husband sends a message, the runner writes the replacement, waits out the quiet window, and sends
  another message
- **Assert:**
  - log: exactly one `Error` record carrying `config_reload_failed` and naming `telegram.nmae`, and no record carries
    the value `x` it was given
  - action: the double shows both turns' completions opening their `system` message with `P1`
  - metrics: `config_reload_total{result="invalid"} += 1`; every other `result` value unchanged
  - metrics: `config_watch_changes_total += 1` — the watch saw the change and the running configuration stayed
  - health: `GET http://127.0.0.1:9090/health` still answers 200, the run unaffected

### E2E-CONFIG-12 — The `image` section is read; an endpoint with userinfo or an empty directory is refused by name
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [§ Validation](../CONFIGURATION.md#validation), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `cfg/ok.json` with `image.endpoint=http://comfyui:8188`, `image.workflow_dir=data/comfyui/workflows` and
  `image.output_dir=data/user` — the section a run reads; two files over it: `cfg/image-userinfo.json` with
  `image.endpoint=http://u:p@comfyui:8188`, and `cfg/image-empty.json` with `image.workflow_dir=""`
- **Action:** start the binary once per file with `--config` naming it; the first is left running
- **Assert:**
  - log: the first run reaches `app: running` and holds no record carrying `config_invalid`
  - exit: `== 1` for `cfg/image-userinfo.json` and for `cfg/image-empty.json`
  - log: each refusal's one `Critical` record names the setting — `image.endpoint`, then `image.workflow_dir` — and
    never its value; `u:p` is in no record

### E2E-CONFIG-13 — The `voice` section is read; a wrong scheme, another engine or a zero bound is refused by name
- **Tag:** [auto-e2e] · drive=process · source: [CONFIGURATION § Keys](../CONFIGURATION.md#keys),
  [§ Validation](../CONFIGURATION.md#validation), [RUNTIME § Exit codes](../RUNTIME.md#exit-codes)
- **Setup:** `cfg/ok.json` with `voice.enabled=false` — the off switch a run reads; three files over it, with
  `voice.endpoint=http://tts:10200`, with `voice.engine="rhvoice"`, and with `voice.max_chars=0`
- **Action:** start the binary once per file with `--config` naming it; the first is left running
- **Assert:**
  - log: the first run reaches `app: running` and holds no record carrying `config_invalid`
  - exit: `== 1` for each of the three files
  - log: each refusal's one `Critical` record names its setting — `voice.endpoint`, `voice.engine`, `voice.max_chars`

## Note

A run whose host named no file starts no watcher: `config_watch_ready == 0`, the start logs the one `Info`, and every
key including `llm.system_prompt` and `logging.level` is restart-only there.
