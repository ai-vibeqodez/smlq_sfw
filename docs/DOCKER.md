# Docker Compose

The graph under `docker/`, the profiles it is built from and the rules `make ci-docker-check` enforces — what the local and production targets drive through `scripts/compose.py`. The ways to run: [Deployment](DEPLOYMENT.md#ways-to-run); the local ones: [Running locally](LOCAL.md).

## Compose services

Four scenarios, each a set of `-f` files that `scripts/compose.py` assembles behind the targets; a run picks one of them for you:

| Scenario | Files | What it is | Reached by |
|---|---|---|---|
| `base` | `docker/compose.yml` | The whole service graph: the release image, every profiled server, the networks and volumes. The other three are built on it | nothing starts it; `make ci-docker-check` renders it |
| `local` | + `docker/compose.local.yml` | The development container — `dev` build, the source tree mounted, `bash` — plus the loopback ports a host-run bot needs | `make local`, `make local-docker` |
| `local-wiremock` | + `docker/compose.local-wiremock.yml` | `local` plus the WireMock double, published on `127.0.0.1:8080`. The double is defined in this file and nowhere else, so no other scenario can start it | `make local-mock`, `make local-docker-mock` |
| `prod` | + `docker/compose.prod.yml` | The bot as it runs: read-only rootfs, `restart: always`, the persistent volumes. The double is refused here | `make prod` |

`smlq_sfw` carries no `depends_on` in `compose.yml` on purpose: Compose would start the named service to satisfy the dependency even under no profile, and the bot must still run without one. Each server's dependency therefore lives in a technical fragment under `docker/profiles/` — `brain-<cpu|gpu>.yml` for the reply server, `embed-<cpu|gpu>.yml` for the embedding server, `rerank-<cpu|gpu>.yml` for the reranker, `comfy.yml` for the image server, `tts.yml` for the speech server and `mock.yml` for the double — which `COMPOSE_LLM_BRAIN` / `COMPOSE_LLM_EMBED` / `--mock` add beside the scenario (the embedding server's device also chooses the reranker, and the model servers' choices bring ComfyUI's and Piper's fragments with them). Compose merges their `depends_on` maps; the fragments are not a scenario and are never passed by hand. A service application code calls is started and waited for by every run target that needs it; one nothing calls yet stays behind its profile. `make ci-docker-check` renders every reachable combination (sixteen plus the local swap profile) and fails on an unpinned image, a service with no health check, a `depends_on` outside its fragment (only `smlq_sfw` waits for the services it calls), a service naming both a CPU and a GPU profile, or a scenario that adds or removes a service — the prose rules here, verified by CI on every pull request and by the release workflow. The `--project-directory` the script passes is what keeps the root-relative paths inside the files (`./app/config.base.json`, `./app/config.prod.json`, `./data`, `./tools/wiremock`) valid, so the raw form is rarely needed.

Every run target takes the same inputs: `COMPOSE_LLM_BRAIN=<cpu|gpu>`, `COMPOSE_LLM_EMBED=<cpu|gpu>`, `COMPOSE_LLM_OBS=<1|0>` and `COMPOSE_SERVICE=<name>` ([DEVELOPMENT § Build loop](DEVELOPMENT.md#build-loop)).

## Development and production Compose

The `local` scenario (`docker/compose.local.yml`, `make local` and `make local-docker`) builds `docker/Dockerfile` with the `dev` target, mounts the source tree, build directory, local state and ccache, and starts an interactive `bash` container. `make local-docker` runs the bot in it; `make local` leaves that container stopped and runs the bot on the host against the servers that scenario publishes on loopback. `make prod` is the one target that runs the bot as its container's own process, from the release image. The scenario publishes metrics on loopback when `metrics_bind` is set to `0.0.0.0:9090`, and the model servers and Piper on loopback for a bot run on the host. A bot started in the container with the same `metrics_bind` is scraped by the [observability profile](#observability-profile) like any other. `--mock` swaps the scenario for `local-wiremock`, which adds the double.

The `prod` scenario (`docker/compose.prod.yml`, `make prod`) makes the bot read-only except for `/tmp`, `/var/run`, and the mounted state volumes. It uses `restart: always` for the bot and persistent volumes for state, models, ComfyUI workspace, and Piper data.

The production image (`docker/Dockerfile.prod`, pushed as `ghcr.io/ai-warevo/smlq_sfw:<version>` and `:latest` — the version tag is the immutable one, `latest` moves with every release) sets no `TZ`: the time zone comes from the environment, `compose.yml` sets it, and a container without it runs in UTC. It installs by name the four shared libraries the release binary loads (`libssl3t64`, `zlib1g`, `libstdc++6`, `libzstd1`); the release workflow runs `--version` through the image's entrypoint before pushing, so a library the image lacks fails the release instead of the deployment. Release images carry no provenance or SBOM attestations, to keep GHCR and local registries free of one extra manifest per tag ([DEPENDENCIES § What is pinned](DEPENDENCIES.md#what-is-pinned-and-what-floats)).

The state root is `/var/lib/smlq`, owned by uid 10001 with mode `0700`. Compose mounts `data` there and `db_data` at `/var/lib/smlq/db`, which is where the conversation database `state.sqlite3` lives (`storage.path`) with its nightly `backups/`; back up the two volumes together.
The speech cache (`voice.cache_dir`, `/var/lib/smlq/tts-cache` by default) is on `data` as well and needs no backup:
a missing note is synthesized again. A voice note waiting for Telegram is written under `outbox` in the session
directory (`telegram.tdlib_db_path`, on `data` by default) and removed once the upload is over. A database that cannot be opened or migrated fails the start with exit 3. The service always logs to stdout; `logging.file` adds an appended rotating file sink. In production the example puts logs on the state volume. The default relative `smlq_sfw.log` is not writable under the read-only production working directory, so the process warns and stdout remains the log.

## Profiles

- `brain-cpu` / `brain-gpu` start `llama-server-cpu` / `llama-server-gpu` (replies) from `ghcr.io/ggml-org/llama.cpp:server-v1.1.1` / `server-cuda-v1.1.1` with the NVIDIA runtime. The reply server already loads the vision projector (`--mmproj`, [Compose services](#compose-services)), so the seeing phase — the image describer — adds a requester to this profile and no service.
- `embed-cpu` / `embed-gpu` start `llama-embed-cpu` / `llama-embed-gpu` (embeddings) from the same two images, and `rerank-cpu` / `rerank-gpu` start `llama-rerank-cpu` / `llama-rerank-gpu` (recall reranking) on the same device.
- `comfyui` starts ComfyUI, which the image generator calls ([LLM § Drawing: the image generator](LLM.md#drawing-the-image-generator)): every run target that starts the model servers selects it too, and the bot waits for its health through `docker/profiles/comfy.yml`. The service carries the same NVIDIA reservation as the GPU reply servers.
- `swap` starts the dev-only `llama-swap` broker and `gpu-gate`; it is selected by `make local-swap` alone and never by `make prod`.
- `tts` starts Piper, which the speech client calls ([LLM § Speech: the synthesizer](LLM.md#speech-the-synthesizer)): like ComfyUI, every run target that starts the model servers selects it too, and the bot waits for its health through `docker/profiles/tts.yml` — the image's own Describe round trip over the Wyoming port, declared on the service so the rendered graph carries it beside every other health check.
- `integration` starts `http-mock`, the WireMock test double ([Running locally](LOCAL.md#test-double-for-http-services)).
- `observability` starts `prometheus` and `grafana`, dashboards over the bot's `/metrics` ([Observability profile](#observability-profile)).

The reply servers (`llama-server-cpu` / `llama-server-gpu`) listen on port `6969` and load
`Qwen4-35B-A3B-Uncensored-Heretic-v2-UD-Q4_K_XL-00001-of-00002.gguf` with its projector at
`/models/mmproj-Qwen4-35B-A3B-BF16.gguf`. `--alias` fixes the model id clients send to `qwen4-35b-a3b` (without it the
server advertises the mount path), and `--jinja` applies the model's native GGUF template; the command also passes
`--chat-template-kwargs '{"enable_thinking": false}'` so the reply has no hidden reasoning. The native template renders
the tool protocol the client sends — a `<tools>` preamble, an assistant turn's `<tool_call>` blocks and each
`role: "tool"` result as the `tool` role. The reply model is a 35B MoE: the 36.24 GB of weights and the 0.90 GB
projector do not fit the 16 GB card, so the shipped command runs `--fit on --fit-target 1536 --load-mode none` with one
8,192-token slot, q8 KV cache and eight threads. It keeps the dense part and KV on the card and the overflow experts in
host RAM; the default reply profile is `brain-gpu` (the `brain-cpu` profile runs the same model on the CPU image and
needs the whole model in host RAM). Measured on the RTX 4080 16 GB with the pinned
`server-cuda@sha256:6bbf1bd33f7f5e12bbeb6d6f08c1df30367bb03727521bc222e286ee083eb5e3`: 15,479 MiB of 16,376 MiB of VRAM
used while the desktop held 2,362 MiB — about 13,117 MiB for the server, 897 MiB free — and host RSS 12.0 GiB after
load, 13.3 GiB at peak on the 31.1 GiB host. `--load-mode none` matters: with the default mmap the CPU-overridden
tensors were about 45× slower in the recorded probe. The reply, embedding and reranking servers remain separate services because each owns its profile and one model; one service name cannot be in two. The embedding servers (`llama-embed-cpu` / `llama-embed-gpu`) listen on `6969` too — each container has its own address, and the bot reaches them by service name — and load `/models/Qwen3-Embedding-0.6B-Q8_0.gguf` with `--embedding --pooling last`, a 2,048-token context (`--ctx-size 2048 -b 2048 -ub 2048`) and `--alias qwen3-embedding-0.6b`, which is the first embedding provider's model and every stored vector's label ([MEMORY § Recall](MEMORY.md#recall)). One server, one model: the reply server does not serve embeddings or reranks. The reranker servers (`llama-rerank-cpu` / `llama-rerank-gpu`) follow the embedding server's device, load `/models/bge-reranker-v2-m3-Q8_0.gguf` with `--reranking` and an 8,192-token context (`--ctx-size 8192 -b 8192 -ub 8192`), and `--alias bge-reranker-v2-m3`, which is what `llm.rerank_model` sends ([MEMORY § The reranker](MEMORY.md#the-reranker)). Its Q8_0 GGUF is about 0.6 GiB. The pinned llama.cpp server image exposes `/rerank`; no image bump is needed. The local scenario publishes the reply server on `127.0.0.1:6969`, the embedding server on `127.0.0.1:6970` and the reranker on `127.0.0.1:6971`, so a host-run bot can use all three. The GGUF files are not bundled in the image, and no flavour mounts `./data/llm`: every profile reads the `models` volume, which `make local-models` fills once per host from `./data/llm` — the reply shards, their projector, the embedding and the reranker GGUFs. It prints the GGUF hashes; verify them against the ones you trust before the first run:

```bash
sha256sum data/llm/*.gguf   # the source of truth
make local-models             # prints the same hashes, read back from the volume
```

The current SHA-256 values are `813130b3bc4ced01bb48cd3957d357d50d9c8643c1d0eb450013bc221cd59c26` (Qwen4 shard 1), `419b93856e79a6f2338160d98d3b6b75042c57786af92c3010405b7b808dc4b4` (shard 2), `db3ccef727493272bd338ca87a3e186caaf5fe442118de1c561f7e07ac15a70e` (projector), `06507c7b42688469c4e7298b0a1e16deff06caf291cf0a5b278c308249c3e439` (embedding GGUF) and `a43c7c9b11a4c1517e5bf95151960e1621d1b72f7a493364b01e386cf1aaa1d3` (reranker GGUF); `docker/model-hashes.txt` is the manifest the release workflow reports and `sha256sum data/llm/*.gguf` is still the byte-level check. The reply model files and the embedding and reranker GGUFs are supplied by the operator, so their pinned hashes are the ones recorded when first loaded; recompute and review all five whenever replacing a file. Model files are changed only through an explicit deployment — no hot swap inside the process ([Replacing a model](DEPLOYMENT.md#replacing-a-model)). The reply and reranker servers use an 8,192-token context, one slot for the reply; the embedding servers use 2,048, because one message is what is embedded. The Qwen4 reply fit is measured above; the embedding and reranking servers share the card with it, so their roughly 0.6 GiB GGUFs have to fit beside the reply placement as well. The adopted Qwen3 embedding placement with the reply server loaded left 135 MiB free ([EVALS § Embedding candidates](EVALS.md#embedding-candidates)); a card with less headroom needs the CPU embedding profile.

ComfyUI uses the dated community image `yanwk/comfyui-boot:cu126-slim-20261215`, pinned by index digest
(`sha256:256855af26055f93d82568101d75691d4908b30c5707e8267cdd47c68e4faf20`). It replaces the previous ai-dock image,
whose last ComfyUI was 0.2.2 and cannot load Krea 2. It listens on `http://comfyui:8188` inside Compose and on
`http://127.0.0.1:8188` on the host; its HTTP API includes `POST /prompt`, `GET /history/{prompt_id}` and `GET /view`.
The image owns and unpacks its ComfyUI code, so only data persists: the named `comfyui-models` volume at
`/root/ComfyUI/models` and `comfyui-custom-nodes` at `/root/ComfyUI/custom_nodes`; under `local` those are
`./tools/ComfyUI/ComfyUI-Shared/models` and `./tools/ComfyUI/ComfyUI-Shared/custom_nodes`. Krea 2's files go into
`models/diffusion_models`, `models/text_encoders`, `models/vae` and `models/loras`; `portrait_v1` needs no custom node.
The API is unauthenticated on the Compose network; host binding is loopback-only. The service starts ComfyUI with
`--disable-pinned-memory`: DynamicVRAM otherwise builds a host buffer that pins the Krea 2 weights in RAM, and on a
host that also holds Qwen4 the first render fails with `HostBuffer.read_file_slice` (ENOMEM); reading file slices
straight to VRAM avoids the host copy, at some cost in load speed.

The generator's templates are not ComfyUI's workspace: they are the `<name>.json` files under `image.workflow_dir`, in
ComfyUI's API format and under the contract of [LLM § Drawing: the image generator](LLM.md#drawing-the-image-generator).
The base deployment mounts the read-only `comfyui-shared` volume at `/var/lib/smlq/comfyui`, so its `workflows/` is the
directory; a host-run bot points at the tracked `./tools/ComfyUI/ComfyUI-Shared/workflows/`, and `local-docker` mounts
that shared directory at `/var/lib/smlq/comfyui`. `take_photo` asks for `portrait_v1`, so a picture needs
`portrait_v1.json` there ([LLM § Drawing: the photo](LLM.md#drawing-the-photo)). The generator reads a template on each
request, so a new version needs no restart.

**The dev GPU swap.** `make local-swap` is the local development loop for the photo path. Its `llama-swap` service (profile `swap`, port `6973` inside the network, no host publication) owns the `llama-server-gpu` and `comfyui` containers through the mounted Docker socket; `make local-swap` creates them stopped first. The broker starts Qwen4 on an LLM request and swaps it out for ComfyUI on the `/comfyui` image route, with the Qwen4 command unchanged and ComfyUI on the same GPU reservation. A `llama-swap` render of Qwen4 stops ComfyUI and vice versa. The `gpu-gate` service (host loopback `127.0.0.1:6972`) is the only endpoint the host bot uses: it forwards `/v1/*` and `/comfyui/*` to the broker, takes a render lease on `/comfyui/prompt`, answers LLM inference with `409` while the lease is held, and releases it on `/comfyui/view`, a failed history, an interrupt or its 600-second ceiling. This keeps a background mood/facts call or a new chat from swapping Qwen4 back in and aborting the render. The bot's swap config points both provider and image endpoint at the gate; the embedding and reranker stay on CPU. The dev images are built from `docker:27-cli` and `python:3.12-slim` pinned digests; `llama-swap` is release v283 checked by SHA-256. They are not part of the production graph.

Piper uses `rhasspy/wyoming-piper:2.5.5`, starts with `ru_RU-dmitri-medium`, and serves Wyoming TCP on `tts:10200` — not HTTP, which is why the bot's speech client is the one adapter that opens a raw TCP connection rather than a libcurl handle. The local scenario publishes it on `127.0.0.1:10200`, so a host-run bot reaches it through `"voice": {"endpoint": "tcp://127.0.0.1:10200"}` in `app/config.local.json`. The voice is downloaded into `piper-data` on the first request that asks for it, and the data persists there. The bot waits for the service's health before it starts (`docker/profiles/tts.yml`), and that health is the image's own check, a Describe round trip that proves the event loop answers — not just that the port is bound.

Every image is pinned by version tag or digest, and the bot image tag follows `VERSION` in the release commit — `make ci-docker-check` fails a file that breaks either rule. Override `services.smlq_sfw.image` in a local override file to run another release.

## Observability profile

```bash
# 1. app/config.prod.json: "metrics_bind": "0.0.0.0:9090" — the default 127.0.0.1 is unreachable from another container
make prod                                         # the bot + servers + Prometheus + Grafana (the default)
make prod COMPOSE_LLM_BRAIN=gpu COMPOSE_LLM_EMBED=gpu
```

Open <http://127.0.0.1:3000/>: Grafana's home page **is** the dashboard — no login (anonymous Viewer, so the UI cannot save over the file), no data source to add, no dashboard to import. `prometheus` scrapes `http://smlq_sfw:9090/metrics` every 5 s and keeps 15 days in the `prometheus-data` volume; `grafana` is provisioned from `tools/grafana/` on every start and keeps no state of its own. Prometheus is capped at 256 MB and Grafana at 384 MB, half a CPU each; measured idle: Prometheus **~35 MB**, Grafana **~220 MB** with **~0.5 % CPU** each (Grafana 13 runs its datasource backends inside the process — a cold start takes some 20 s before the page answers, and under a refreshing dashboard it peaked at 256 MB, which is why its limit is not the bot's). The dashboard refreshes every 5 s:

| Panel | Reads | What it tells you |
|---|---|---|
| Metrics endpoint | `up{job="smlq_sfw"}` | `DOWN` until step 1 is done, or while the bot is not running |
| Telegram session / connection | `tg_health_authorized`, `tg_health_connected` | `Authorized` after the login; `Connected` only once TDLib reports `connectionStateReady` — the same two gauges the container health check greps, which is liveness plus the session and not `/ready` ([DEPLOYMENT § Health check](DEPLOYMENT.md#health-check)) |
| Uptime | `tg_health_uptime_seconds` | Seconds since the process started; resets on every restart |
| Since last message received / LLM ok | the `*_timestamp_seconds` gauges as `time() − gauge` | `never` before the first event |
| Messages received /s, sent /s | `tg_messages_received_total`, `tg_messages_sent_total` by `status` | `filtered` = refused by the inbound filter; **`dropped` = the outbound token bucket (`outbound_rate`) ran dry or the session was unauthorized — the rate-limit signal**; `error` = Telegram rejected the send |
| Message processing time | `tg_message_processing_seconds` p50/p95/p99 | Received → reply published, the presence pause included |
| LLM requests /s | `llm_requests_total` by `status` | **`rate_limited` = HTTP 429 from the model server**; `unavailable`, `timeout`, `invalid_response` are the other failure codes |
| LLM generation latency | `llm_generation_latency_seconds` p50/p95/p99 | One completion, retries included, to the 45 s deadline |
| LLM failure ratio | share of `llm_requests_total{status!="ok"}` over 5 m | A fallback reply is a sent `ok` **and** a failed completion; the sent counter alone cannot show it |
| Embedding requests /s | `embedding_requests_total` by `status` | **`error` = the embedding server is unreachable or slow, so the reply goes out without recall**; `dimension_mismatch` = a vector not the resolved embedding provider's configured dimension wide, stored but never compared |
| Embedding failure ratio | share of `embedding_requests_total{status!="ok"}` over 5 m | A failed embedding never drops a message or a reply: it only keeps that vector out of recall |
| Recall search latency | `memory_search_latency_seconds` p50/p95/p99 | The cosine search alone, the query embedding excluded |
| Recall hits per search | `memory_search_hits` sum / count | Average hits a search returned; zero is a real answer — nothing similar is stored yet |
| Current mood | `mood_label`, `mood_valence`, `mood_arousal`, `mood_energy` | The band (one 1/0 series per band, the current one at 1) and the three components of the state the last reply loaded or updated |
| Contact standing | `attitude_updates_total` by `label` and `attitude_proposals_total` by `outcome` | A contact's standing by the label an exchange left it in, and by why a reply's proposal became one or did not: `applied`, `unanswered`, `invalid`, `unstored`, `cancelled` |
| Mood proposals | `mood_proposals_total` by `outcome` | Why a reply's proposal moved the mood or did not: `applied`, `unanswered` (the call failed), `invalid` (the schema refused the answer), `unstored` (the store refused the write), `cancelled` (a stop ended it) |
| Personality version / Profile age | `personality_version`, `personality_approved_timestamp_seconds` | The approved profile the reply path holds — `0` is the fallback `llm.system_prompt` — and how long ago it was approved; `personality_examples` is the same profile's example count, in `/metrics` |
| Config watch | `config_watch_ready`, `config_watch_changes_total`, `config_watch_last_change_timestamp_seconds` | **`0` = no watch: every setting is restart-only.** The edits it saw since start and the instant of the last one |
| Config reloads | `config_reload_total` by `result` | `applied` / `restart_only` / `unchanged` / `invalid` — what the last reload did, beside what the watch saw |
| Active chats | `active_chats` | Distinct chats with an accepted message in the last 24 hours of this process; no chat id is a label |
| Storage size | `storage_size_bytes` | The conversation SQLite file and its WAL, sampled every minute; the disk-pressure signal |
| Backup age | `time() − backup_last_success_timestamp_seconds` | The newest verified backup's write time; `never` until a night succeeds, yellow past 26 h and red past 48 h |
| TTS cache | `tts_cache_bytes`, `tts_cache_hits_total` | The voice-note cache's size under `voice.cache_dir` and the notes answered without a synthesis |
| Service availability | success share of `llm_requests_total`, `embedding_requests_total`, `transcription_requests_total`, `vision_requests_total`, `tts_requests_total`, `image_generation_total`, `web_fetch_total`, `mcp_tool_calls_total` over 5 m | Whether each external service is answering and which one is failing |
| Queue depth | `brain_waiting_chats`, `deferred_turns_pending`, `image_job_queue_depth` | The three bounded waits: the one turn lane, the deferred queue and the image job gate |
| Proactive suppression | `proactive_suppressed_total` by `reason`, `proactive_sent_total`, `proactive_attempts_total` | Why Initiative did not write, beside what it did send |
| Bus handler failures | `bus_handler_failures_total` | An event-bus handler threw and that event was lost; the `app: bus handler error` line names the exception |
| MCP | `mcp_servers_total{transport,status}`, `mcp_tool_calls_total{status}` | Configured servers by state and their tools' calls by outcome |

Change the dashboard by editing `tools/grafana/dashboards/smlq_sfw.json`: Grafana polls the file every 30 s, so a save is live without a restart. The scrape config is `tools/prometheus/prometheus.yml` and needs `docker compose restart prometheus`. Grafana listens on `127.0.0.1:3000` **only** and runs as anonymous Viewer: the dashboards are read-only in the UI, and publishing the port wider still needs an auth provider first (`GF_AUTH_*`, [Grafana › Configure security](https://grafana.com/docs/grafana/latest/setup-grafana/configure-security/)). The matching `down` stops both, like every profiled service.

A bot run on the host (`make local-run`, any preset) is scraped by the second job, `smlq_sfw_host`: Prometheus reaches it as `host.docker.internal:9090`. On Docker Desktop (Windows, macOS) that name resolves to the host by itself and reaches the default loopback bind — measured, a bot on `127.0.0.1:9090` was scraped every 5 s — while on a Linux Docker Engine the `extra_hosts` on the `prometheus` service maps it to the host gateway and the bot needs `"metrics_bind": "0.0.0.0:9090"`. `make local` starts the two dashboards beside the servers for that case. Usually one of the two bots is up, so the endpoint panel takes the max over both jobs and reads `UP` when either answers.
