# Deployment

## Ways to run

One base, `config.base.json`, plus one override per way to run the bot ([Configuration § Files](CONFIGURATION.md)).
Five targets cover every place the bot runs; the three model servers are chosen by two device variables and the
dashboards are on by default. `make help` lists every target; the variables are `COMPOSE_LLM_BRAIN=<cpu|gpu>`,
`COMPOSE_LLM_EMBED=<cpu|gpu>` and `COMPOSE_LLM_OBS=<1|0>`.

| The bot runs… | With the real servers | With the WireMock double |
|---|---|---|
| **On the host** — `make local` | `make local-models` once per host, then `make local`: the reply server on `127.0.0.1:6969`, the embedding server on `127.0.0.1:6970` and the reranker on `127.0.0.1:6971`, then the host binary. `llm.providers[0].endpoint: http://127.0.0.1:6969`, `llm.embedding_providers[0].endpoint: http://127.0.0.1:6970`, `llm.rerank_endpoint: http://127.0.0.1:6971` | `make local-mock`: the double on `127.0.0.1:8080`. `llm.use_mock: true`, `http_mock.endpoint: http://127.0.0.1:8080` |
| **In the development container** — `make local-docker` | `make local-models` once per host, then `make local-docker` (the default reply is gpu and the embedding/reranker cpu; `COMPOSE_LLM_BRAIN` and `COMPOSE_LLM_EMBED` choose the devices); the container waits for its servers' health checks, ComfyUI's included. The base names the default `http://llama-server-gpu:6969` reply, `http://llama-embed-cpu:6969` embedding and `http://llama-rerank-cpu:6969` reranker; a mode file that selects another device overrides the three endpoints with the matching `-cpu`/`-gpu` names | `make local-docker-mock`; the container waits for the double. `llm.use_mock: true`, with `http_mock.endpoint` at its default `http://http-mock:8080` |
| **In the release image** — `make prod-login` once, then `make prod` | `make prod-models` once per host, then `make prod` (or with the two device variables) — the bot runs beside the servers it names and waits for their health checks, ComfyUI's included. The same `llm.providers` / `llm.embedding_providers` / `llm.rerank_endpoint` as the container | not available: `--mock` exits 2 under a production scenario — the double never reaches a production graph |

Every mode has its own override over `config.base.json`, and each target passes its own as `--config`: a container
one names the Compose services, a host-run one the loopback ports. A command-line `SMLQ_CONFIG_PATH` picks another
file ([Running locally](LOCAL.md)). The dashboards are part of every target unless `COMPOSE_LLM_OBS=0`; a
container bot needs `"metrics_bind": "0.0.0.0:9090"`, a host-run bot on Docker Desktop is reached on the default
loopback bind too ([Docker Compose](DOCKER.md#observability-profile)). `make local-down` and `make prod-down` stop
the services of every profile, and the helpers (`local-logs`, `local-shell`, `local-config`, `local-models` and the
`prod-*` ones) maintain the stack.

## Release

The release is one reviewed workflow, `.github/workflows/on_wfd__release.yml`. Start it from **Actions → on_wfd__release →
Run workflow**; the optional version is an `X.Y.Z` override of `VERSION`. It calls the same shared build and sanitizer
workflows as every pull request and `main`, with the same inputs and image, so the Release binary is built on the pinned
base image by the same toolchains. The shared build runs format/tidy, the test suite and `make smoke`; a separate check
job renders every Compose combination with `make ci-docker-check` and writes the dependency and model hashes to the run
summary from [`scripts/release_hashes.py`](../scripts/release_hashes.py) and
[`docker/model-hashes.txt`](../docker/model-hashes.txt). The image push and the commit/tag/GitHub Release wait on the
`review` job, whose `release` environment must carry required reviewers (and should allow `main` only). The workflow
dispatch starts the run; the environment approval is the review; nothing is pushed, tagged or published before it.

The release dry run, on a checkout with the release toolchain, is:

```bash
make local-gate PRESET=clang-22-libcxx-debug
make test PRESET=gcc-15-debug
make asan && make tsan
make coverage                         # where gcovr and the coverage toolchain are installed
make smoke PRESET=clang-22-libcxx-debug
make ci-docker-check
python3 scripts/release_hashes.py
```

`make local-gate` covers format, the 500-line limit, the test suite, lint, the generated rules and debt pages and the
documentation index; the extra run above adds the GCC build, both sanitizers, coverage, the installed-binary smoke and
the Compose render check the workflow runs.

## Starting the bot with a model server

The production target is the whole graph — the bot, the three servers it names and, by default, the dashboards:

```bash
cp app/config.prod.json.example app/config.prod.json  # then fill the Telegram credentials and the session key
openssl rand -hex 32  # telegram.tdlib_db_key — set it before the first login; the template's placeholder is refused by name
make prod                                         # gpu reply + cpu embedding + cpu reranker
make prod COMPOSE_LLM_EMBED=gpu                   # the embedding and reranker on CUDA too
make prod COMPOSE_LLM_BRAIN=cpu                   # the CPU reply profile (needs the model in host RAM)
make prod COMPOSE_LLM_OBS=0                       # the bot and its servers alone
```

The production overlay mounts `app/config.prod.json` at `/app/config.json` and `app/config.base.json` beside it, both
read-only; `make prod-login` runs the same service with the same mounts.

The bot waits for its servers' health checks (the fragments under `docker/profiles/` — the three model servers,
ComfyUI and Piper), so its first replies do not fall back and its first picture request finds the image server up.
The first `llm.providers` entry, the first `llm.embedding_providers` entry and `llm.rerank_endpoint` in `config.prod.json` must name the servers
`COMPOSE_LLM_BRAIN` / `COMPOSE_LLM_EMBED` start — the CPU and GPU servers have two names each, so one file cannot
address both; the base names the default GPU reply and CPU embedding/reranking, and the mode file overrides the device names. `make prod-down` stops every service of every profile (a plain `docker compose down` leaves the
profiled servers running); `make prod-logs [COMPOSE_SERVICE=<name>]` follows a container's logs; `make prod-shell`
opens a bash in the bot container; `make prod-config` renders the merged production model without starting anything,
and `make prod-models` fills the models volume. The WireMock double is local only: `--mock` is refused under
`prod-*` with exit 2, and `make local-docker-mock` is its counterpart ([Test double](LOCAL.md#test-double-for-http-services)).

## Replacing a model

The model files are outside the image and live in the `models` volume. A replacement is an explicit deployment, never a
hot swap inside the process. The model values in this repository are the current deployment defaults, not permanent
choices: update the provider entry's `model` (and embedding `dimension`), the server file and alias, and the recorded
evidence, but never the provider id — `local-chat` and `local-embed` name roles, not models. Put the new GGUF files (the
reply shards and their projector included) in `data/llm`, check their bytes against the manifest, load them into the
volume, and restart the servers:

```bash
sha256sum data/llm/*.gguf   # compare with docker/model-hashes.txt
make prod-models
make prod-down && make prod                                    # the default is gpu reply, cpu embedding and reranker
```

`make prod-models` prints the hashes it sees in the volume. `make prod-down` followed by
`make prod` restarts the bot and the three selected servers; the first completion after the restart moves
`llm_health_last_ok_timestamp_seconds` and `/ready` becomes `200`. `llm_requests_total{status="ok"}` rising without
`unavailable`, `timeout` or `invalid_response` is the confirmation that the new files load and answer. A server that
cannot load them logs `llm: transient failure` or `llm: HTTP …` and `/ready` stays `503` with
`model: no completion has succeeded since the start`; `make prod-logs COMPOSE_SERVICE=llama-server-cpu` (or `-gpu`)
shows the server's own startup error.

## First-time login

The session lives in `telegram.tdlib_db_path`, normally the `data` volume, so authentication happens once. The conversation lives in `storage.path`, normally the `db_data` volume; back up both together ([Memory](MEMORY.md#the-database)). The configured `telegram.phone` selects the login mode.

With an empty phone (the default), login is by QR. The bot prints an in-process Unicode QR code and waits for Telegram → Settings → Devices → Link Desktop Device. It also prints the `tg://login?token=…` fallback for terminals or scanners that cannot read the QR. That link is a bearer credential and is never written to logs.

With `telegram.phone` set, Telegram sends a code to the account's apps or SMS and the bot prompts for it. A rejected number is terminal; there is no runtime fallback from phone login to QR. If 2FA is enabled, a password prompt follows without echo. Rejected codes and passwords are retried up to `telegram.auth_max_attempts`; expired codes, rejected TDLib parameters, registration, and unsupported authorization states are not retried.

The service has no interactive stdin. `make prod-login` runs the first login interactively with the service stopped, so two TDLib instances never share the session directory — stop the bot, run the image's entrypoint once with a TTY (`docker compose run --rm --no-deps -it smlq_sfw`), start the service again:

```bash
make prod-login            # production target; it runs the bot entrypoint with a TTY
```

The same three steps by hand:

```bash
docker compose --project-directory . -f docker/compose.yml stop smlq_sfw
docker compose --project-directory . -f docker/compose.yml run --rm --no-deps -it smlq_sfw
docker compose --project-directory . -f docker/compose.yml up -d
```

If a credential cannot be read or attempts are exhausted, the bot logs `channel_auth_fail`, exits with code `2`, and the restart policy starts it again. Run the interactive command and inspect `docker compose logs smlq_sfw`.

### Re-authentication

A session that was logged out, revoked, or lost with its directory is empty on the next start. The bot logs
`channel_tg: auth — wait_phone_number, requesting QR` and then the QR code or its `tg://login?token=…` fallback, and
the container health check fails while `tg_health_authorized` is `0`. The session directory is a credential: do not
delete it to force a login unless you intend to lose the old session. Stop the service and run the interactive
entrypoint, scan the code with **Settings → Devices → Link Desktop Device**, then start the service again:

```bash
make prod-login
make prod-logs COMPOSE_SERVICE=smlq_sfw | grep 'channel_tg: auth'
```

`make prod-login` is the exact three steps — `stop smlq_sfw`, `run --rm --no-deps -it smlq_sfw`, then `up -d`; the
entrypoint prints the QR. The successful path ends with `channel_tg: auth — ready, fetching own user id` and
`channel_tg: auth — ready`; the connection gauge becomes `1` only after TDLib reports `connectionStateReady` and the
health pipeline of [Health check](#health-check) passes. With `telegram.phone` set the same interactive command asks
for the code and then the 2FA password instead of the QR.

## Proxy

Set `telegram.proxy` to a Telegram share link when direct access is blocked:

```json
"proxy": "tg://proxy?server=127.0.0.1&port=1042&secret=dd00112233445566778899aabbccddeeff"
```

MTProto links use `tg://proxy?...` or `https://t.me/proxy?...` with `server`, `port`, and `secret`. SOCKS5 links use `tg://socks?...` or `https://t.me/socks?...` with `server`, `port`, and optional `user`/`pass`. TDLib receives the MTProto secret untouched, including hex and base64url secure forms. A rejected proxy fails startup because the configured route was intended to avoid the direct path. Secrets and SOCKS credentials are never logged.

The setting is authoritative: a start without a link disables a proxy remembered in the TDLib session. In a container, `127.0.0.1` means the container itself.

## Session at rest

The session directory contains `td.binlog` and the Telegram authorization key. Anyone who can read it can use the account without a code or 2FA.

- **Permissions:** both halves make the leaf owner-only: POSIX sets mode `0700` (and re-modes an existing directory open to group or others), Windows replaces its DACL with a protected one that grants the owner full access and nobody else anything. A start that cannot write that protection fails instead of continuing.
- **Encryption:** `telegram.tdlib_db_key` is hex-decoded and sent to TDLib as `database_encryption_key`. Use `openssl rand -hex 32` for a random key, and set it before the first login. Without one, TDLib uses its published fixed default and startup warns that file permissions are the remaining protection. The production template `app/config.prod.json.example` ships a placeholder the start refuses by name until a real key replaces it; the five local templates keep the empty default.

An existing session directory keeps the key it was created with — or the default, when it had none: TDLib never re-keys a session. Starting it with another key, or switching between a key and the default, fails with exit `2` (TDLib answers `401`, and the log names the remedy). To migrate, move the directory aside, start again, authenticate, and remove the old directory only after verifying the new session.

## Backups and restore

The bot backs its own conversation up: once a night, at local 02:00, a copy of the one database file lands in
`backups/` beside it on `db_data`. The copy is SQLite's `VACUUM INTO`, so it is consistent while the bot runs, and it is
integrity-checked before it counts; the newest seven days are kept, and the newest four Sundays with them —
[Memory § Backups](MEMORY.md#backups). Nothing an operator does makes one, and nothing else is in it: the session
directory (`telegram.tdlib_db_path`) is a credential rather than history and the speech cache is rebuilt on demand
([Docker Compose](DOCKER.md#development-and-production-compose)). The backup lives on the same volume as the database,
so a volume that is lost takes both: copy `db_data` off the host if the history matters more than the disk.

The last night's outcome is in the directory and in the log:

```bash
docker compose --project-directory . -f docker/compose.yml exec smlq_sfw ls -l /var/lib/smlq/db/backups
docker compose --project-directory . -f docker/compose.yml logs smlq_sfw | grep 'backup:'
```

A `backup: wrote … verified` `Info` line is a night that succeeded; a `backup: skipped` `Warn` (no room on the volume,
today's file already there, the directory unusable) or a `backup: copy failed` `Error` is a night that did not, and
the files before it are then the newest ones. A failed night never touches what the earlier nights produced. The
dashboard's Backup age panel is `time() − backup_last_success_timestamp_seconds`; it reads `never` until a verified
copy exists and yellow past 26 hours, red past 48.

**Restore.** Stop the bot, put a backup in the database's place, start it again:

```bash
docker compose --project-directory . -f docker/compose.yml stop smlq_sfw
docker compose --project-directory . -f docker/compose.yml run --rm --no-deps --entrypoint sh smlq_sfw \
  -c 'cp /var/lib/smlq/db/backups/state-2025-12-09.sqlite3 /var/lib/smlq/db/state.sqlite3 && rm -f /var/lib/smlq/db/state.sqlite3-wal /var/lib/smlq/db/state.sqlite3-shm'
docker compose --project-directory . -f docker/compose.yml up -d
```

The restored file stands alone: the `-wal` and `-shm` files of the database it replaces are removed with it, because
SQLite would replay them onto the restored file. A backup taken by an older image migrates on the first start, like
any other database this build opens, and a backup taken by a newer one is refused with exit `3` — the code itself says
so. The same steps on the host are the two `cp`s against the `db_data` mountpoint.

The drill is the same command: `app/tests` copies a backup into a directory of its own, opens it through the store and
reads the conversation back, so the file a night wrote is known to restore before it is ever needed.

## Database migration

Migrations run when the process opens `storage.path`; there is no separate migration command. Back up the database
first (the nightly backup in `backups/` is one; a stopped copy is also safe), then start the new image and read what it
did:

```bash
make prod-logs COMPOSE_SERVICE=smlq_sfw | grep -E 'storage: conversation database ready|app: conversation database unavailable'
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw \
  curl -fsS http://127.0.0.1:9090/ready
```

A successful start logs `storage: conversation database ready path=/var/lib/smlq/db/state.sqlite3 schema=<n>` and `/ready`
answers `ready`. A database this build cannot open or migrate ends the start with exit `3`; the log carries
`app: conversation database unavailable` and the failure’s code, `/ready` answers `503` with
`storage: the schema is not migrated to this build` until the start succeeds, and `sqlite_errors_total{kind="schema"}`
moves. A database written by a newer build is refused rather than downgraded; restore the pre-upgrade backup instead of
starting a newer image against an older schema.

## Health check

Two questions, two answers: **liveness** is `/health`, and **readiness** is `/ready` ([health endpoint](RUNTIME.md#health-endpoint)).

The Compose health check — the `healthcheck` in `docker/compose.yml` and the image's own `HEALTHCHECK` — requires both `tg_health_authorized 1` and `tg_health_connected 1` from `/health`. QR login has a 300-second start period. An authorized cached session can still be unable to receive messages when Telegram is blocked, so authorization alone is not enough; the connected gauge turns on only after TDLib reports `connectionStateReady`.

The check is deliberately on those two gauges and not on `/ready`. `/ready` is the honest "may this bot serve now": 200 only while the session is authorized and connected, every migration of this build ran, and the reply model answered at least once since the start — otherwise 503, with each failing condition on its own line. Liveness must not depend on any external service, and the container check must not either: an unreachable model or a lost Telegram connection never ends the process, so neither may read as a dead container. The model condition in particular would flag a bot nobody has written to yet — no completion has succeeded, and it is working exactly as intended. `/ready` is for whatever routes work to the bot: a load balancer, an orchestrator's readiness probe, a monitoring page. A container marked unhealthy is not restarted by Compose (`restart:` acts on exit, not on health), so neither page can restart a healthy process.

The LLM is outside the container check for the same reason it is outside liveness. A failed generation degrades to the fallback reply, so an unreachable llama-server is not a reason to restart the bot; `llm_health_last_ok_timestamp_seconds` on `/health` tells an operator since when the model last answered, and `llm_requests_total{status}` on `/metrics` says why it stopped. `/ready` does wait on the first successful completion since the start, and a later failure does not take that back. The embedding server is outside both: an unreachable embedding server costs the older excerpts and nothing else, and `embedding_requests_total{status}` shows it. The [observability profile](DOCKER.md#observability-profile) graphs all of them.

The endpoints are unauthenticated: any client that reaches `metrics_bind` can read all three pages. The default bind is loopback for that reason, and a non-loopback one (`0.0.0.0:9090`, which is what the Compose `observability` profile needs to scrape a container) must sit on a network nothing untrusted shares. The server runs a fixed pool of worker threads and applies a request deadline, so a few slow or half-open scrapes cannot starve `/health` — [health endpoint](RUNTIME.md#health-endpoint) is the scrape a deployment check depends on.

See [Runtime](RUNTIME.md) for endpoint details and [Configuration](CONFIGURATION.md) for `metrics_bind` and secret handling.


## Operating incidents

The commands below run from the checkout. `make prod-logs COMPOSE_SERVICE=<name>` follows one container;
`make prod-shell COMPOSE_SERVICE=smlq_sfw` opens a shell in the bot. The metrics one-liner reads the bot's endpoint from
inside the Compose network, where `metrics_bind` is reachable:

```bash
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw \
  curl -fsS http://127.0.0.1:9090/metrics
```

### ComfyUI failures

```bash
make prod-logs COMPOSE_SERVICE=comfyui
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw \
  curl -fsS http://127.0.0.1:9090/metrics | grep -E 'image_generation_total|image_job_queue_depth|image_job_latency_seconds'
```

`image_generation_total{status="job_fail"}`, `status="output_invalid"` or `status="timeout"` is a picture request that
did not produce a delivered photo; `image_job_queue_depth` above zero is the bounded wait for the one job and its
hourly budget. The matching log is `comfy: job failed`, `comfy: job timed out` or
`comfy: job timed out in the queue … one job runs at a time and four an hour`. Check the server's own health with
`docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml --profile comfyui exec smlq_sfw curl -fsS http://comfyui:8188/system_stats`.

### Piper / TTS failures

```bash
make prod-logs COMPOSE_SERVICE=tts
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw \
  curl -fsS http://127.0.0.1:9090/metrics | grep -E 'tts_requests_total|tts_cache_hits_total|tts_cache_bytes'
```

`tts_requests_total{status="error"}` or `status="timeout"` is a voice note that was not synthesized; `speech: synthesis
failed` is the matching `Error`, and `speech: the cache is skipped` is the `Warn` that the note was made uncached. The
`tts` container's health check is a Describe round trip over the Wyoming port: the bot waits for it before starting when
the TTS profile is selected.

### Transcription and web failures

```bash
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw \
  curl -fsS http://127.0.0.1:9090/metrics | grep -E 'transcription_requests_total|web_fetch_total|web_items_total'
make prod-logs COMPOSE_SERVICE=smlq_sfw | grep -E 'speech: transcription failed|web: WEB_'
```

`transcription_requests_total{status="error"}` or `status="timeout"` is a voice note that could not be heard, with
`speech: transcription failed` in the log. `web_fetch_total{status="rejected"}`, `status="error"` or `status="timeout"`
is a fetch the allowlist, the caps or the deadline refused; `web_items_total{status="error"}` is a document the store
could not keep, and the log names it `web: WEB_FETCH_FAIL`, `web: WEB_CONTENT_REJECTED` or `web: WEB_DOCUMENT_UNSTORED`.
Neither failure ends the run or drops a reply that did not depend on it.

### Disk pressure

```bash
df -h
docker system df
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw sh -c 'df -h /var/lib/smlq; du -sh /var/lib/smlq/* /var/lib/smlq/db/* 2>/dev/null'
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml logs --tail=200 smlq_sfw | grep -E 'backup: skipped|backup: copy failed'
```

The Storage size panel is `storage_size_bytes` (database plus WAL) and TTS cache size is `tts_cache_bytes`; a backup
that could not fit logs `backup: skipped — … bytes needed and … free on …`, and its rotation then leaves the earlier
nights in place. Free space on the host or the `data`/`db_data` volumes: old backups and the TTS cache are safe to
delete, the session directory and the database are not. A full volume also ends a start with exit `3`; the log names the
unwritable path and `sqlite_errors_total` or the store's `memory_*_total{status="error"}` moves.

### Rate-limit incidents

```bash
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml logs --tail=200 smlq_sfw | grep -E 'flood-wait|rate limit|HTTP 429|timed out in the queue'
docker compose --project-directory . -f docker/compose.yml -f docker/compose.prod.yml exec smlq_sfw \
  curl -fsS http://127.0.0.1:9090/metrics | grep -E 'flood_wait_total|tg_messages_sent_total|llm_requests_total|proactive_suppressed_total'
```

A Telegram flood wait is `channel_tg: flood-wait on <operation>` and `flood_wait_total`; the channel pauses the account
for the server's delay and does not retry before it. An inbound sender over its cooldown is `channel_tg: rate limit —
dropped message` and `tg_messages_received_total{status="filtered"}`; an outbound burst over the bucket is
`tg_messages_sent_total{status="dropped"}`. A model server answering `429` is `llm_requests_total{status="rate_limited"}`
and `llm: HTTP 429`; a photo request past the image gate's hourly budget waits and shows as
`image_job_queue_depth`/`image_generation_total{status="timeout"}` with the `comfy: job timed out in the queue` line.
The dashboard's LLM failure ratio, Messages sent/received and proactive suppression panels show the same incidents.
