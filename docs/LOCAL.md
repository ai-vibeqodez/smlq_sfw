# Running locally

Four ways to run the bot on your own machine, and one for production: the bot on the host beside Docker sidecars, the bot inside the development container, either of those against the WireMock double instead of a model, and production, which is always everything in Docker. The matrix of where the bot runs × what answers the LLM, with the config file each case needs, is [Deployment § Ways to run](DEPLOYMENT.md#ways-to-run). Toolchains and the build loop: [Development](DEVELOPMENT.md#build-loop). The production deployment: [Deployment](DEPLOYMENT.md).

## From source, on the host

```bash
cp app/config.local.json.example app/config.local.json # telegram.api_id and telegram.api_hash
make ext-deps PRESET=clang-22-libcxx-debug     # msvc-debug on Windows
make deps PRESET=clang-22-libcxx-debug         # clones ../tpl and ../tobus beside the checkout if missing
make build PRESET=clang-22-libcxx-debug
make test PRESET=clang-22-libcxx-debug
make smoke PRESET=clang-22-libcxx-debug        # --version and --help, no credentials
make local-run PRESET=clang-22-libcxx-debug    # the bot itself: QR login in the terminal
```

The inner loop, the commit gate and the toolchains: [Development](DEVELOPMENT.md#build-loop). Every setting and the secret policy: [Configuration](CONFIGURATION.md). `make local-run` logs in interactively — QR by default, a code with `telegram.phone` set, both described in [Deployment](DEPLOYMENT.md#first-time-login) — into the directory `telegram.tdlib_db_path` names, and the conversation into `storage.path`. [`app/config.base.json`](../app/config.base.json) carries the container's `/var/lib/smlq/...` paths and
`app/config.local.json` overrides them with `data/` paths inside the checkout.

`.env` at the repository root is a legacy leftover from before the config files and nothing reads it: delete it rather than fill it in, since a file holding real credentials that no code opens is only a copy to leak. What a local session does need is a `telegram.tdlib_db_key` (`openssl rand -hex 32`, hex in the mode's file): left empty, TDLib encrypts the session under its published default key, so `telegram.tdlib_db_path` contents are readable by whoever gets the directory ([Session at rest](DEPLOYMENT.md#session-at-rest)).

**On Windows** the same six commands with `PRESET=msvc-debug` ([Development](DEVELOPMENT.md#toolchains-and-presets) for the toolchain: MSVC 19.5 with the VS 18 generator, CMake 4.3+, Conan, Python 3, and GNU make — `choco install make`). `make ext-deps` builds TDLib there for the first time and takes a while. The bot ends up as `dist\msvc-debug\bin\smlq_sfw.exe`. CI's Windows job runs `make ext-deps`, `make build` and `make test && make smoke` exactly, so those are known to work from `cmd.exe`; `make local-models` is not, and its recipe is POSIX shell (`ls … || { … }`) — run that one from Git Bash with `sh.exe` on the `PATH`, or load the files by hand as [Profiles](DOCKER.md#profiles) describes.

## The ways to run it

The servers and the dashboards are one graph; the two variables pick the servers and the third the dashboards:
`COMPOSE_LLM_BRAIN=<cpu|gpu>` and `COMPOSE_LLM_EMBED=<cpu|gpu>` choose each server's device (reply gpu, embedding cpu by default; the
reranker follows the embedding server), `COMPOSE_LLM_OBS=<1|0>` adds Prometheus + Grafana (on by default). ComfyUI comes
up beside the three model servers in every
run but the double's, because the image generator calls it; its workflow templates are read from
`./tools/ComfyUI/ComfyUI-Shared/workflows/` as the host-run template's `image.workflow_dir` names them, and its models
and custom nodes live under `./tools/ComfyUI/ComfyUI-Shared/{models,custom_nodes}`
([Docker Compose](DOCKER.md#profiles)). The GGUFs go into the models volume once per host:

```bash
make local-models                                             # once per host: the GGUFs from ./data/llm into the models volume
make local                                                    # bot on the host, servers + dashboards in Docker
make local COMPOSE_LLM_EMBED=gpu                               # the embedding and reranker on CUDA too
make local COMPOSE_LLM_OBS=0                                  # no dashboards
make local-swap                                               # dev GPU swap: Qwen4 <-> ComfyUI, bot on the host
```

`make local-swap` is the local photo-development target. It creates the Qwen4 and ComfyUI containers stopped, starts
the dev-only `llama-swap` broker and `gpu-gate` proxy with the CPU embedding/reranker pair, and builds and runs the
host binary with `app/config.local-swap.json` (`make local-run SMLQ_CONFIG_PATH=app/config.local-swap.json` does the
last step). The bot's provider and `image.endpoint` point at the gate on `127.0.0.1:6972`, with the image path
`/comfyui`; the direct servers keep their usual ports. The gate holds a render lease while ComfyUI makes a picture:
LLM requests get `409` and the photo continues, so no chat reply is made while the photo renders, as the photo path
intends. Copy `app/config.local-swap.json.example` to the untracked file and add the Telegram credentials. The broker
is dev-only; `make prod` never selects the swap profile. `make local-swap` does not support `make local-docker`. The
first Qwen4 load after ComfyUI releases the card is slow; the model load is the 55-second path documented in DOCKER.

`make local` starts the reply, embedding and reranking servers and the dashboards, then builds and runs the host binary —
the same `local-run` as above, so Ctrl+C stops the bot and `make local-down` the containers. The model loads for a
while after the servers start; until `http://127.0.0.1:6969/health` answers, the first replies are the fallback text.
Grafana opens on <http://127.0.0.1:3000/>. `app/config.local.json` carries the loopback endpoints
(`http://127.0.0.1:6969`, `http://127.0.0.1:6970` and `http://127.0.0.1:6971`), and `metrics_bind` can stay on the default `127.0.0.1:9090`
under Docker Desktop.

## The development container

`make local-docker` is the same graph with the bot inside the development container — the `local` scenario's `bash`
image ([Docker Compose](DOCKER.md#development-and-production-compose)). The image is built once; the source tree,
`build/`, `dist/`, `data/` and a ccache volume are mounted, so a code change rebuilds only what ninja sees stale and
never the image. `make local-run` then runs inside the container.

```bash
cp app/config.local-docker.json.example app/config.local-docker.json  # credentials, then the device below
make local-docker COMPOSE_LLM_EMBED=gpu                        # the reply is gpu by default
```

Ctrl+C stops the bot, `make local-down` the containers. The target passes `app/config.local-docker.json` as `--config` (a
command-line `SMLQ_CONFIG_PATH=<path inside the mounted tree>` picks another file). Inside the container the bot must
read the endpoints of the servers it runs: the base names the default `http://llama-server-gpu:6969` reply,
`http://llama-embed-cpu:6969` embedding and `http://llama-rerank-cpu:6969` reranker, and a mode file that picks another
device overrides them with the matching `-cpu`/`-gpu` names. `"metrics_bind": "0.0.0.0:9090"` is in the template
([Observability profile](DOCKER.md#observability-profile)). The first build inside the container
compiles the Conan dependencies for its preset (`gcc-15-debug`); they live in the container's writable layer, so they
survive `docker compose stop` but not `make local-down`. The mounted `build/` keeps its stamps across that `down`, so
`make local-docker` checks the dependency folders the stamps were minted against and, when the recreated container no
longer has them, drops the stamp and rebuilds the dependencies itself instead of failing in `find_package`.

`make local-shell` opens a bash in that container, `make local-logs` follows a service's logs
(`COMPOSE_SERVICE=<name>` picks another), `make local-config` renders the merged model without starting anything, and
`make local-models` loads the GGUFs through the Docker API (`tar | docker run -i`), not a bind — the daemon resolves
a bind against its own filesystem and cannot see a checkout on a network share. ComfyUI and Piper are started with
the model servers, and the container waits for their health as for theirs; a host-run bot reaches Piper on the loopback
port the scenario publishes, which is what `voice.endpoint` names in `app/config.local.json`.

## Test double for HTTP services

`make local-mock` and `make local-docker-mock` swap the model servers for the double: the first starts `http-mock`
and the host bot with `app/config.local-wiremock.json`, the second the development container beside it with
`app/config.local-docker-wiremock.json` (copy both templates first). Both set `llm.use_mock` to `true` and name the
double's own fixture models, `mock-chat` and `mock-embedding` (768 dimensions), so neither mock mode follows the
production model choices. The host bot reaches the double on `http://127.0.0.1:8080`, the container one as
`http://http-mock:8080` (the base default). The double answers both the completion and the embedding call; the reranker
stays off while `llm.use_mock` is on. The mock and real mode files differ in their provider entries, so switch modes
with the matching file; flipping only `llm.use_mock` in a real config is not enough.

```bash
cp app/config.local-wiremock.json.example app/config.local-wiremock.json
cp app/config.local-docker-wiremock.json.example app/config.local-docker-wiremock.json
make local-mock                                  # http-mock + the dashboards + the host bot
make local-docker-mock                           # the development container against the double
curl -s http://127.0.0.1:8080/__admin/requests   # what the bot sent
```

Mappings live in `tools/wiremock/mappings/` and bodies in `tools/wiremock/__files/`, both mounted read-only, and are
loaded at start — restart the service after editing one. A chat case is selected by a marker in the **last `user`
message** of the request, never by a header, so the same path a Telegram message takes drives every case; a marker
that appears only in earlier context does not match. Markers are a test input and never enter a config file.

| Marker in the last user message | Response | What it exercises |
|---|---|---|
| *(none)* | `200`, `finish_reason: "stop"`, a plain-text `message.content` | the happy path |
| `LLM_TEST_UNAVAILABLE` | connection reset | connect failure (`llm_unavailable`) |
| `LLM_TEST_500` | `500` on every call | both retries, then the fallback reply; `curl http://127.0.0.1:8080/__admin/requests` shows three attempts |
| `LLM_TEST_429` | `429` with `Retry-After: 1` | the rate-limited path |
| `LLM_TEST_TIMEOUT` | `200` after 50 s | the 45-second total deadline (`llm_timeout`); each run waits the deadline |
| `LLM_TEST_MALFORMED` | `200`, truncated JSON body | a parse failure (`llm_invalid_response`) |
| `LLM_TEST_EMPTY` | `200`, `finish_reason: "length"`, empty `content` | empty output (`llm_invalid_response`) |

The reply is not the only completion the bot sends: after it, the fact extraction asks the same endpoint with the
`facts` schema in `response_format`, and the mood proposal asks it again with the `mood` schema. Both mappings
(`chat-completions-facts.json` and `chat-completions-mood.json`) are selected by that schema's name rather than by a
marker, because the burst they read is the husband's own text. They answer one canned fact and a small positive delta,
so a mock run stores a fact and moves the chat's mood, logging `brain: fact stored` and `brain: mood proposal applied`
at Debug instead of one `Warn` per reply ([Memory § Facts](MEMORY.md#facts), [§ Mood](MEMORY.md#mood)).

`POST /v1/embeddings` always answers with the fixture model `mock-embedding` and the deterministic 768-dimension vector in `__files/llm/embeddings-success.json`;
`llm.use_mock: true` routes the embedding call to the double as well as the completion, so a run against the double
stores and searches vectors exactly as a run against the model would. The envelopes were captured from a live llama.cpp
server: a reply turn is plain assistant `content` (the mock's is one greeting), `reasoning_content` is filled while
`content` stays empty when `max_tokens` runs out mid-thought, and the server answers `200` either way — so
`finish_reason` is what tells a complete turn from a cut one. The mock has no tool scenario: it answers no call turn,
so a mock run never produces a tool call. `__files/t2i` and `__files/tts` hold response bodies for the image and voice
features and get their mappings with the task that gives the double their protocols: the double answers no ComfyUI
route and no tool turn, so a mock run starts no image server and never asks for a picture. It never speaks for Piper
either: that service speaks Wyoming over TCP, which an HTTP double cannot answer, so a mock run starts no speech
server and a voice request against the double fails to connect — one `tts_synthesis_fail`, nothing retried.
