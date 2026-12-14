# Deployment

## Ways to run

One base, `config.base.json`, plus one override per way to run the bot ([Configuration § Files](CONFIGURATION.md)).
Five targets cover every place the bot runs; the two servers are chosen independently and the dashboards are on by
default. `make help` lists every target; the variables are `COMPOSE_LLM_BRAIN=<cpu|gpu>`,
`COMPOSE_LLM_EMBED=<cpu|gpu>` and `COMPOSE_LLM_OBS=<1|0>`.

| The bot runs… | With the real servers | With the WireMock double |
|---|---|---|
| **On the host** — `make local` | `make local-models` once per host, then `make local`: the reply server on `127.0.0.1:6969` and the embedding server on `127.0.0.1:6970`, then the host binary. `llm.endpoint: http://127.0.0.1:6969`, `llm.embedding_endpoint: http://127.0.0.1:6970` | `make local-mock`: the double on `127.0.0.1:8080`. `llm.use_mock: true`, `http_mock.endpoint: http://127.0.0.1:8080` |
| **In the development container** — `make local-docker` | `make local-models` once per host, then `make local-docker COMPOSE_LLM_BRAIN=cpu` or `gpu` with `COMPOSE_LLM_EMBED` the same; the container waits for its servers' health checks, ComfyUI's included. `llm.endpoint: http://llama-server-cpu:6969` or `http://llama-server-gpu:6969`, with `llm.embedding_endpoint` following the same suffix | `make local-docker-mock`; the container waits for the double. `llm.use_mock: true`, with `http_mock.endpoint` at its default `http://http-mock:8080` |
| **In the release image** — `make prod-login` once, then `make prod` | `make prod-models` once per host, then `make prod` (or with the two device variables) — the bot runs beside the servers it names and waits for their health checks, ComfyUI's included. The same `llm.endpoint` / `llm.embedding_endpoint` as the container | not available: `--mock` exits 2 under a production scenario — the double never reaches a production graph |

Every mode has its own override over `config.base.json`, and each target passes its own as `--config`: a container
one names the Compose services, a host-run one the loopback ports. A command-line `SMLQ_CONFIG_PATH` picks another
file ([Running locally](LOCAL.md)). The dashboards are part of every target unless `COMPOSE_LLM_OBS=0`; a
container bot needs `"metrics_bind": "0.0.0.0:9090"`, a host-run bot on Docker Desktop is reached on the default
loopback bind too ([Docker Compose](DOCKER.md#observability-profile)). `make local-down` and `make prod-down` stop
the services of every profile, and the helpers (`local-logs`, `local-shell`, `local-config`, `local-models` and the
`prod-*` ones) maintain the stack.

## Starting the bot with a model server

The production target is the whole graph — the bot, the two servers it names and, by default, the dashboards:

```bash
cp app/config.prod.json.example app/config.prod.json  # telegram credentials; the file names the device's servers
make prod                                         # cpu reply + cpu embedding
make prod COMPOSE_LLM_BRAIN=gpu COMPOSE_LLM_EMBED=gpu
make prod COMPOSE_LLM_OBS=0                       # the bot and its servers alone
```

The production overlay mounts `app/config.prod.json` at `/app/config.json` and `app/config.base.json` beside it, both
read-only; `make prod-login` runs the same service with the same mounts.

The bot waits for its servers' health checks (the fragments under `docker/profiles/` — the two model servers and
ComfyUI), so its first replies do not fall back and its first picture request finds the image server up. `llm.endpoint` and `llm.embedding_endpoint` in `config.prod.json` must name the servers
`COMPOSE_LLM_BRAIN` / `COMPOSE_LLM_EMBED` start — the CPU and GPU servers have two names each, so one file cannot
address both; the template names the CPU pair. `make prod-down` stops every service of every profile (a plain `docker compose down` leaves the
profiled servers running); `make prod-logs [COMPOSE_SERVICE=<name>]` follows a container's logs; `make prod-shell`
opens a bash in the bot container; `make prod-config` renders the merged production model without starting anything,
and `make prod-models` fills the models volume. The WireMock double is local only: `--mock` is refused under
`prod-*` with exit 2, and `make local-docker-mock` is its counterpart ([Test double](LOCAL.md#test-double-for-http-services)).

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
- **Encryption:** `telegram.tdlib_db_key` is hex-decoded and sent to TDLib as `database_encryption_key`. Use `openssl rand -hex 32` for a random key. Without one, TDLib uses its published fixed default and startup warns that file permissions are the remaining protection.

TDLib never re-keys a session. Starting a directory with another key, or switching between a key and the default, fails with exit `2`. To migrate, move the directory aside, start again, authenticate, and remove the old directory only after verifying the new session.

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
the files before it are then the newest ones. A failed night never touches what the earlier nights produced.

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

## Health check

Two questions, two answers: **liveness** is `/health`, and **readiness** is `/ready` ([health endpoint](RUNTIME.md#health-endpoint)).

The Compose health check — the `healthcheck` in `docker/compose.yml` and the image's own `HEALTHCHECK` — requires both `tg_health_authorized 1` and `tg_health_connected 1` from `/health`. QR login has a 300-second start period. An authorized cached session can still be unable to receive messages when Telegram is blocked, so authorization alone is not enough; the connected gauge turns on only after TDLib reports `connectionStateReady`.

The check is deliberately on those two gauges and not on `/ready`. `/ready` is the honest "may this bot serve now": 200 only while the session is authorized and connected, every migration of this build ran, and the reply model answered at least once since the start — otherwise 503, with each failing condition on its own line. Liveness must not depend on any external service, and the container check must not either: an unreachable model or a lost Telegram connection never ends the process, so neither may read as a dead container. The model condition in particular would flag a bot nobody has written to yet — no completion has succeeded, and it is working exactly as intended. `/ready` is for whatever routes work to the bot: a load balancer, an orchestrator's readiness probe, a monitoring page. A container marked unhealthy is not restarted by Compose (`restart:` acts on exit, not on health), so neither page can restart a healthy process.

The LLM is outside the container check for the same reason it is outside liveness. A failed generation degrades to the fallback reply, so an unreachable llama-server is not a reason to restart the bot; `llm_health_last_ok_timestamp_seconds` on `/health` tells an operator since when the model last answered, and `llm_requests_total{status}` on `/metrics` says why it stopped. `/ready` does wait on the first successful completion since the start, and a later failure does not take that back. The embedding server is outside both: an unreachable embedding server costs the older excerpts and nothing else, and `embedding_requests_total{status}` shows it. The [observability profile](DOCKER.md#observability-profile) graphs all of them.

The endpoints are unauthenticated: any client that reaches `metrics_bind` can read all three pages. The default bind is loopback for that reason, and a non-loopback one (`0.0.0.0:9090`, which is what the Compose `observability` profile needs to scrape a container) must sit on a network nothing untrusted shares. The server runs a fixed pool of worker threads and applies a request deadline, so a few slow or half-open scrapes cannot starve `/health` — [health endpoint](RUNTIME.md#health-endpoint) is the scrape a deployment check depends on.

See [Runtime](RUNTIME.md) for endpoint details and [Configuration](CONFIGURATION.md) for `metrics_bind` and secret handling.
