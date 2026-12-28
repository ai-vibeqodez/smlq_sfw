# Configuration

## Files

Settings live in a tracked base plus one override per way to run the bot. [`config.base.json`](../app/config.base.json)
carries every shared default and no credentials; each mode's file names it with `"extends": "config.base.json"` and
overrides only what differs, credentials included. Copy the mode's tracked template before its first run — drop the
`.example` suffix:

| Target | File | Template |
|---|---|---|
| `make local`, `make local-run` | `app/config.local.json` | `app/config.local.json.example` |
| `make local-swap` | `app/config.local-swap.json` | `app/config.local-swap.json.example` |
| `make local-docker` | `app/config.local-docker.json` | `app/config.local-docker.json.example` |
| `make local-mock` | `app/config.local-wiremock.json` | `app/config.local-wiremock.json.example` |
| `make local-docker-mock` | `app/config.local-docker-wiremock.json` | `app/config.local-docker-wiremock.json.example` |
| `make prod` | `app/config.prod.json` | `app/config.prod.json.example` |

The mode files hold the Telegram credentials, so they are git-ignored and kept out of the Docker image;
`app/config.base.json` and the templates are tracked. `extends` is one level: the named file (relative to the file that
names it) is merged under the selected one — objects merge key by key, every scalar or array replaces the base's, the
selected file wins — and the base may not extend another file. A key neither file names keeps its built-in default;
an unknown root key names the file that holds it, and a section key is rejected by dot path. Every file is capped at 1
MiB.

Environment variables and `.env` are not used for settings. The only environment input is `SMLQ_CONFIG_PATH`, which
selects the configuration file when `--config` is absent; the run targets pass their mode's file as `--config` and a
command-line `SMLQ_CONFIG_PATH=` overrides it. In Compose, the production overlay mounts `./app/config.prod.json` at
`/app/config.json` with `./app/config.base.json` beside it; the development container reads the mounted tree. Both
are read-only.

## Keys

The model names and dimensions in the defaults below are the current shipped deployment values, not permanent
choices; a model replacement changes the provider entry, the server files and the evidence, not the provider ids
([Deployment § Replacing a model](DEPLOYMENT.md#replacing-a-model)).

| Key | Description |
|---|---|
| `telegram.api_id`, `telegram.api_hash` | Telegram API credentials from [my.telegram.org](https://my.telegram.org/apps) (required). The id must be positive and the hash exactly 32 hexadecimal characters. |
| `telegram.phone` | Account number in international form (`+15551234567`) for code login instead of QR. Default empty, which selects QR login. Never logged. |
| `telegram.husband_user_id` | Owner user ID with full access; required and positive. |
| `telegram.tdlib_db_path` | TDLib session directory. It is created owner-only (mode `0700` on POSIX, a protected owner-only DACL on Windows); an existing directory open to others is restricted with a warning. Its `outbox` subdirectory holds a voice note the channel wrote for TDLib to upload, owner-only too, for the seconds the upload takes. |
| `telegram.tdlib_db_key` | Hex-encoded TDLib database key. Generate one with `openssl rand -hex 32`. Default empty uses TDLib's published default key and produces a warning. The value must be even-length hex and at least 16 bytes; it is never logged. The production template `app/config.prod.json.example` carries the placeholder `GENERATE_WITH_openssl_rand_hex_32`, which this rule refuses by name: a production start requires a real key; the local templates leave it empty. |
| `telegram.auth_max_attempts` | Rejected login code or 2FA password attempts before the channel fails (default `3`). |
| `telegram.connect_timeout_sec` | Seconds in one connection window before another attempt opens (default `60`). |
| `telegram.connect_attempts` | Connection windows tolerated before terminal failure (default `5`). Reaching `ready` resets the count. |
| `telegram.receive_failure_limit` | Consecutive receive iterations that may fail before the channel terminates (default `3`). |
| `telegram.proxy` | Telegram proxy share link for MTProto or SOCKS5, or empty for a direct connection. See [Proxy](DEPLOYMENT.md#proxy). Secrets and credentials are never logged. |
| `telegram.contact_rate`, `telegram.husband_rate` | Inbound token buckets per contact and owner, each with `burst` and `refill_per_sec`. Defaults are `3`/`1/3` and `20`/`2`. |
| `telegram.message_rate` | Per-chat outgoing `sendMessage` bucket (default `burst=2`, `refill_per_sec=1/3`). One refill period of it, plus 250 ms, is the shortest pause between two pieces of a live reply, so each piece finds the token the last one spent ([EVENT_FLOW § A reply sent while it is written](EVENT_FLOW.md#a-reply-sent-while-it-is-written)). |
| `telegram.outbound_rate` | Process-wide bucket shared by throttled outbound requests (default `burst=20`, `refill_per_sec=1/3`). A TDLib 429 pauses the bucket for the stated retry-after. |
| `telegram.answer_groups` | Whether a message in a group or a channel is answered at all, default `false`: a reply there is a broadcast, never an accident ([DOMAIN_RULES § Chat](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), `RULE-CHAT-12`). It opens answering only — management stays the owner's command whatever it says — and it is restart-only on a reload, like every `telegram` key. |
| `llm.providers` | Ordered chat endpoints, 1–8 entries, default one `local-chat` at `http://llama-server-gpu:6969` sending `qwen4-35b-a3b`. Index order is priority: a provider that answers 402, 408, 429, 5xx, a connect failure or a timeout is followed by the next; 400, 401 and 403 stop the call with the provider named. Each entry is `{name, endpoint, api_key, model}`: `name` is unique across both arrays and matches `[a-z0-9-]` in 1–32 characters, `endpoint` follows the same `http://`/`https://` base-URL rule as `http_mock.endpoint` (under `gpu`, `http://llama-server-gpu:6969`; on the host, `http://127.0.0.1:6969`), `model` is non-empty, and an empty `api_key` omits the `Authorization` header while a non-empty one is sent as `Bearer` and never logged ([LLM § Fallthrough](LLM.md#fallthrough)). The shipped names identify roles and are metric labels, never the model: a model replacement keeps them. An entry may also carry `daily_token_cap` and `daily_cost_micros` (whole numbers `>= 0`; unset is no cap) and the cost rates `input_cost_micros_per_mtok` and `output_cost_micros_per_mtok` (whole numbers `>= 0`, integer micro-units per million tokens); once either cap is reached the entry is skipped for the rest of the UTC day and the next one is tried, and a call that finds every entry over its cap fails `llm_unavailable`. The budget fields are part of the provider entry, so they are restart-only with the arrays. A legacy `llm.endpoint` or `llm.model` is refused by name with its array replacement. |
| `llm.min_timeout_sec` | Lower bound in seconds for one chat/decode attempt and for the image describer; default `0` means every per-call deadline stands as written (the production providers keep those). Dev-only cold-start relief for the local GPU swap, see [DOCKER § Profiles](DOCKER.md#profiles). Whole number `0..3600`; a streamed reply's first-chunk and total deadlines rise with it. |
| `llm.use_mock` | Routes every reply and every embedding to the WireMock test double at `http_mock.endpoint` instead of the configured providers, default `false`; the reranker stays off while it is on, because the double answers no `/rerank`. The one switch behind the `integration` profile; the mock templates name the double's own fixture models, so use the matching mock or real mode file rather than flipping only this boolean ([LOCAL § Test double](LOCAL.md#test-double-for-http-services)). The double answers from canned mappings, never from a model; the bot logs a `Warn` at start while it is on. |
| `http_mock.endpoint` | Base URL of the one WireMock double every HTTP service is mocked by — the LLM's completions and embeddings through `llm.use_mock` now, and a later feature when the double is given its protocol — default `http://http-mock:8080` (the Compose service name; `http://127.0.0.1:8080` on the host, where the development override publishes it). Same URL rule as a provider endpoint; validated whether or not anything is switched to it. |
| `image.endpoint` | Base URL of the ComfyUI server the image generator submits its jobs to, default `http://comfyui:8188` (the Compose service name). Same URL rule as a provider endpoint, validated whether or not a picture is ever asked for. A bot run on the host uses `http://127.0.0.1:8188` ([DOCKER](DOCKER.md#profiles)). |
| `image.submit_timeout_sec` | One `POST /prompt` grace in seconds, default `30` (the client's own bound). The dev GPU swap sets it higher so a cold ComfyUI container can start; whole number `1..600`. |
| `image.workflow_dir` | The directory the versioned workflow templates are read from — one `<name>.json` per template, in ComfyUI's API format — default `/var/lib/smlq/comfyui/workflows`: the shared workflow volume's `workflows/` directory as the bot container mounts it, read-only. A template is read on each request, so a new version needs no restart. Non-empty, no control bytes ([LLM § Drawing: the image generator](LLM.md#drawing-the-image-generator)). |
| `image.output_dir` | Where a finished picture is written before the channel uploads it, default `/var/lib/smlq/user` — on the state volume; `data/user` in a local run. The directory is made owner-only on first use, because what lands there is the husband's alone to see. Non-empty, no control bytes. |
| `voice.enabled` | Whether she speaks at all, default `true`: a voice note is synthesized only when something asks for one. Off is the documented "no voice" — no client is built, so the voice phase's tool is not registered and nothing ever connects to the speech service ([LLM § Speech](LLM.md#speech-the-synthesizer)). |
| `voice.engine` | The engine this build speaks to, default `piper` — the one there is, the Wyoming Piper service of the Compose graph, which the composition root picks the client by. Another name is a typo and fails the start. Part of the speech cache's key, so a new engine invalidates what was synthesized before. |
| `voice.endpoint` | Where the speech service listens, default `tcp://tts:10200` (the Compose service name): `tcp://` with a DNS name or an IPv4 host and a port in 1–65535, and nothing else — a path, a userinfo or a query has nowhere to go in a TCP connection. A bot run on the host uses `tcp://127.0.0.1:10200` ([DOCKER § Profiles](DOCKER.md#profiles)). Validated whether or not voice is enabled. |
| `voice.max_chars` | The most text one request carries, default `1000` code points — about a minute of speech. A longer request is refused before any connection is opened, never cut — by `record_audio` first, as a result the model reads. A whole number `>= 1`; voice's off switch is `voice.enabled`, not a zero here. |
| `voice.cache_dir` | Where the notes the synthesizer made are kept between requests and across restarts, default `/var/lib/smlq/tts-cache` on the state volume; a bot run on the host writes `data/tts-cache`. One file per note, named by the SHA-256 of the engine, the engine's version as the service names it, the voice, the speed and the text — never by who asked ([LLM § Speech](LLM.md#speech-the-synthesizer)). Empty is the documented "no cache": every request is synthesized. A non-empty value must carry no control byte, because it is logged. Checked whether or not voice is enabled. |
| `voice.cache_max_entries` | The most notes the cache keeps, default `2000`; past it, the oldest written is evicted first. A whole number `>= 1`; the cache's off switch is the empty `voice.cache_dir`, not a zero here. |
| `voice.cache_max_bytes` | The most bytes of notes the cache keeps, default `2147483648` (2 GiB), evicting oldest-first past it; a note bigger than the whole bound is not kept rather than evicting everything for it. A whole number `>= 1`. |
| `web.enabled` | Whether the bot reads the public web at all, default `false`: off is the documented "no web" — no source is built, so nothing is ever fetched from a third-party site. On, the configured feeds are polled into the store every fifteen minutes and a public page can be read on demand ([EVENT_FLOW § A web document](EVENT_FLOW.md#a-web-document)). |
| `web.feeds` | The RSS 2.0 and Atom feeds polled for documents, default `[]` (none). Each a public HTTPS address — `https://` with a DNS name or IPv4 host, an optional port in 1–65535, and no userinfo, whitespace or control bytes; a fragment is dropped, since a server never sees it. The host is public by its text: `localhost` and an IPv4 literal outside the globally routable space (the loopback, the private, the link-local and the unspecified address among them) are refused, and a name that resolves to such an address is refused when the fetch connects, the resolved address being held to the same rule — a feed that lives on a private host is moved to a public name. Checked by key, each feed named by its index, whether or not web is enabled; the reason never echoes the address, which may carry a credential in its query. The only addresses read as feeds: a feed is never discovered from a page, and no link inside a page is followed. |
| `web.fetch_timeout_sec` | One fetch's whole time in seconds, default `10`, its redirects included — at most three, each hop held to the feeds' address rule. A whole number `>= 1`; web's off switch is `web.enabled`, not a zero here. |
| `web.max_body_bytes` | The largest body one fetch holds before any parsing, default `1048576` (1 MiB). The transport stops reading past it and the page is refused whole, never cut. A whole number `>= 1`. |
| `web.dedup_minutes` | How long the store remembers a document's canonical address, default `60`: the poll hands the store a cutoff of `wake-up − dedup_minutes`, and a document whose address the store holds from inside the window — or with an unchanged excerpt, whatever its age — adds nothing ([EVENT_FLOW § A web document](EVENT_FLOW.md#a-web-document)). A whole number `>= 1`. |
| `mcp.enabled` | Whether configured MCP servers contribute tools at all, default `false`: off is the documented "no MCP" — no client is built, so no configured server is ever contacted and no MCP tool reaches the catalog. On, the tool executor lists each server in the background at most once a minute and merges its tools as `mcp__<server>__<tool>` under the caps of [RULE-ACCESS-10](DOMAIN_RULES.md#access--who-may-interact); a server that is down contributes none and never blocks a reply. |
| `mcp.servers` | The MCP servers to reach, default `[]` (none). Each entry names a server uniquely (`name`) and picks one of the two transports this build speaks (`transport`): `http` gives the JSON-RPC `endpoint` — an `http://` or `https://` URL with a host — and a `headers` map sent as `Name: value` with every request; `stdio` gives a non-empty `command`, the program resolved through `PATH` and never through a shell, an `args` list passed verbatim, and an `env` map that is the child's whole environment plus `PATH`, never the parent's other variables. The header and env values are secrets, wiped with the rest of the configuration and never logged, formatted into an error or put in a metric; a stdio server's stderr is drained and counted without being kept ([MODULES § OS primitives](MODULES.md#os-primitives) owns the child). The keys of the other transport are refused on the wrong one. `connect_timeout_sec` (default `2`, in `1..60`) and `call_timeout_sec` (default `10`, in `1..600`) bound one connection and one tool call. Each server's tools are normalized (`[a-z0-9_]`, at most 64 characters), reduced to the safe schema subset, and capped at 16 per server, 32 MCP tools and 64 in the catalog; a refused tool is one `mcp_tools_rejected_total{reason="name|schema|bound"}` and a call failure is an error result, never a message ([RUNTIME § Health endpoint](RUNTIME.md#health-endpoint) names the metrics). Each entry is checked by its index, and a refusal never echoes a value. |
| `llm.system_prompt` | The persona every reply is built on, sent as the `system` message before the husband's. The default is Samantha's character (Russian, messenger-short, never out of role) and `config.base.json` carries it verbatim; non-empty. ~1,500 characters, inside the 1,200-token system budget of the 8,192-token context ([LLM § The reply contract](LLM.md#the-reply-contract)) — a longer replacement is paid on every turn. |
| `llm.embedding_providers` | Ordered embedding endpoints, 1–8 entries, default one `local-embed` at `http://llama-embed-cpu:6969` sending `qwen3-embedding-0.6b` with dimension `1024`; the shipped name identifies the role and is a metric label, not the model. Each entry has the same `{name, endpoint, api_key, model}` fields and rules as `llm.providers`, plus an optional embedding-only `dimension` (a positive whole number): when set, the vector size must match it or the call is `embedding_dimension_mismatch`; when omitted, the model's own dimension is taken. A fallback provider writes its vectors under its own model and dimension, so the stored rows from the previous provider are skipped until re-embedded ([MEMORY § Recall](MEMORY.md#recall)). The optional daily cap and cost fields of `llm.providers` apply to an embedding entry too; its reported prompt tokens are counted as embedding tokens. A legacy `llm.embedding_endpoint`, `llm.embedding_model` or `llm.embedding_dimension` is refused by name with its array replacement. |
| `llm.rerank_endpoint` | Base URL of the reranker model server, default `http://llama-rerank-cpu:6969` (the Compose service name; `http://127.0.0.1:6971` for a bot run on the host). Empty is the documented off switch: no rerank call and `rerank_requests_total{status="disabled"}`. A non-empty value uses the same URL rule as a provider endpoint; restart-only on reload. |
| `llm.rerank_model` | The model name sent as `model` to `/rerank`, default `bge-reranker-v2-m3` (the alias the Compose reranker is started with). Non-empty when the endpoint is set; a model with no endpoint is allowed and never sent. The query and candidate texts are never sent as labels or logs. |
| `llm.tools.max_rounds` | How many generations one message's tool loop may make, default `4`. `1` is a plain reply with no tools; every round after the first follows a turn that asked for work, so a model that keeps asking is stopped here. A whole number in `1..16`; the loop's other bounds (four calls a round, 1,000 tokens of results, 10 s a tool and 90 s a message) are the turn's own and are not settings ([Event flow § A message, end to end](EVENT_FLOW.md#a-message-end-to-end)). |
| `logging.level` | `TRACE`, `DEBUG`, `INFO`, `WARN`, `ERROR`, or `CRITICAL`, case-insensitive. Default `INFO`. |
| `logging.file` | Appended rotating log file, default `smlq_sfw.log`; empty means stdout only. The file is the operator's alone to read, since it carries chat and user ids: it is created with mode `0600`, one an earlier build left readable by others (`0644`) is restricted to that mode at start with one `Warn`, and every rotated file gets the same mode. A missing parent directory is created owner-only (`0700`); one that exists keeps its mode. The path must name a regular file: a FIFO or a device such as `/dev/null` is refused with one `Warn`, and the run logs to stdout only. A file that cannot be made owner-only or opened gets no file sink either — one `Warn`, stdout only. A log another account reads (a `logrotate` run as a different user) no longer can. |
| `logging.max_size_mb`, `logging.max_files` | Rotation size and retained rotated files. Defaults are `16` MiB and `3`. |
| `storage.path` | The one SQLite database, default `/var/lib/smlq/db/state.sqlite3` (the Compose `db_data` volume at `/var/lib/smlq/db`). Its parent directory is created owner-only; the file holds the conversation in clear text. The nightly backup is a copy in `backups/` beside it, so it needs no setting of its own ([Memory § Backups](MEMORY.md#backups)). Non-empty. A local run needs its own writable path ([Local](LOCAL.md)). |
| `storage.retention_days` | Raw messages kept, counted from their own Telegram date (default `365`). The nightly cleanup at local 03:00 deletes what is older ([Memory](MEMORY.md#retention)). Must be `> 0`. |
| `storage.trace_retention_days` | Debug-journal rows kept, counted from the store's own UTC clock (default `7`). The same nightly cleanup deletes what is older; the journal is metadata only ([Runtime § Turn traces](RUNTIME.md#turn-traces)). Must be `> 0`. |
| `facts.enabled` | Extract facts from the reply's burst after the reply is published, default `true`. Off means no extra generation and no fact writes; the reply path is identical either way ([MEMORY § Facts](MEMORY.md#facts)). |
| `facts.extract_contacts` | Also extract from a contact's chat, default `false`: a contact's message is not the husband's memory. The husband's chat is the default source, and `telegram.husband_user_id` is what names him. |
| `facts.min_confidence` | The confidence a stored fact must reach to be recalled into the reply prompt, default `0.6`. In `0..1`. A fact below it stays stored and unused, so a low-confidence extraction costs the prompt nothing ([MEMORY § Facts](MEMORY.md#facts)). |
| `quiet_hours.start`, `quiet_hours.end` | The one night the bot recognises, as `HH:MM` local time: `22:00` and `08:00` default, a half-open window — `22:00` is night, `08:00` is morning — that wraps midnight when `start` is the later of the two. Both ends are exactly `HH:MM` in `00:00..23:59` and may not be equal; the window is shared, so the presence phase's sleep gate and the proactive policy cannot disagree about when she sleeps. |
| `proactive.enabled` | Whether she may write first, default `false`. An off switch is the whole of it: the tick keeps running and the policy answers `disabled`, so the counter on `/metrics` says the feature is off rather than going silent ([RUNTIME § Health endpoint](RUNTIME.md#health-endpoint)). |
| `proactive.cooldown_hours` | Hours between two proactive messages in one chat, default `6`, the wait measured from the intent rather than from the delivery. `0` means no cooldown; a negative value is a typo and fails the start. |
| `proactive.daily_budget` | Proactive messages one chat may receive per local calendar day, default `2`. `0` means never; a negative value fails the start. Counted by `quiet_hours`' calendar day, so midnight resets it. |
| `proactive.ignore_quiet_hours` | The owner's explicit override: with it `true` the proactive policy writes inside the night as at any other time, default `false`. It is the only override — no other setting or runtime state bypasses `quiet_hours` (the presence phase's sleep gate reads the same window and does not consult it). |
| `presence.chatting_window_min` | How long a chat counts as being in a conversation: his last message younger than this many minutes makes the state `chatting`, and the turn's gate leaves the next word to the reply path rather than writing first on top of it. Default `10`, half-open, `0` meaning never. A negative value fails the start. The state itself is derived on every read and never stored ([Event flow § The proactive turn](EVENT_FLOW.md#the-proactive-turn)). |
| `presence.defer_replies` | Whether a message that arrives while she sleeps is stored and answered when the quiet window ends, default `false`. Off, it is answered immediately: the gate changes when a reply is written, never whether, and a store failure while it is on answers immediately too, with one `Warn` ([Event flow § The deferred turn](EVENT_FLOW.md#the-deferred-turn), `RULE-BRAIN-05`). |
| `presence.deferred_max_age_hours` | How long a deferred message may wait before the queue drops it instead of resuming it, default `12`, half-open — a message exactly this old still resumes. `0` means every queued turn expires at once; a negative value fails the start. |
| `media.transcription.endpoint` | Base URL of the speech service that transcribes a voice note (the Compose service name when one runs beside the bot), default empty. Empty is the documented "hearing is off": a note is then dropped with the reason `no transcriber is configured` rather than answered from nothing. A non-empty value is the same base URL rule as a provider endpoint, and it decides at start-up whether a voice note is admitted ([DOMAIN_RULES § Chat](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), `RULE-CHAT-13`). |
| `media.transcription.model` | The model the speech service transcribes with, sent as the request's `model` part, default empty. It is the model the service was started with (for a faster-whisper server, its `Systran/faster-whisper-…` name); the endpoint decides whether hearing is on, and an endpoint with no model fails the start, because a request naming no model is one the service cannot answer. A model with no endpoint is allowed and never sent. |
| `media.max_file_bytes` | The largest spoken file this process will hold for one voice note, default `20971520` (20 MiB). A note Telegram reports above it is dropped before any download, and it is also the largest note the channel sends as a voice note: one over it is refused before TDLib is asked; `IChannelQueries::download_media` downloads under the larger of it and `media.max_image_bytes`, so a file the filter admitted is never re-refused by the read. It is also the cap the owner's file transfers are held to before anything moves — `media.max_image_bytes` for an image kind — so the same number bounds a voice note, an upload and a download. A whole number `>= 1`. |
| `media.voice_max_seconds` | The longest voice note that is answered, default `300` (five minutes). A note above it is dropped before any download. A whole number `>= 1`; hearing's off switch is the empty endpoint, not a zero cap. |
| `media.vision_enabled` | Whether an image — a photo, a sticker, a video-note thumbnail — is admitted by the channel's filter, default `true`. Off is the documented "seeing is off": an image is then dropped with the reason `vision is off, no image is described` rather than answered. Seeing names no server of its own — the description is the reply model's — so the flag is the whole switch, and it decides at start-up whether an image is admitted ([DOMAIN_RULES § Chat](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), `RULE-CHAT-14`) — and whether `take_photo` is registered at all: with no describer there is nothing to judge a generated picture by, so the tool is simply not in the catalog ([LLM § Drawing: the photo](LLM.md#drawing-the-photo)). |
| `media.analyse_contacts` | Also admit a contact's image, default `false`: his picture is not read until the operator asks for it, because describing every contact's image is a cost with no user. The husband's images are admitted whatever this says. |
| `media.max_image_bytes` | The largest image file this process will hold for one photo, sticker or thumbnail, default `20971520` (20 MiB). An image Telegram reports above it is dropped before any download, and it is also the largest file the channel uploads as a photo: one over it is refused before TDLib is asked. A whole number `>= 1`. |
| `media.description_max_chars` | How many characters of the model's description of an image reach the prompt, default `2000`. The adapter cuts the answer to this many code points, never inside one, before caching it ([LLM § Seeing](LLM.md#seeing-the-describer)). A whole number in `1..4294967295`; seeing's off switch is `media.vision_enabled`, not a zero here. |
| `media.vision_model` | The model the describer asks the reply server for, sent as `model`, default empty. Empty means the primary chat provider's model: the reply server loads one model and its projector, so a second name would be a model the server has not. The description cache is keyed by the model, so changing it is a new description, not a stale one. |
| `brain.typos_enabled` | Renders every outgoing reply with the character's typos: one 2 % adjacent-code-point swap and one 2 % keyboard-neighbour substitution per message, never inside a URL, path, identifier or emoji sequence. Default `true`; off answers the model's reply unchanged and skips the randomness ([MEMORY § Human typos](MEMORY.md#human-typos)). |
| `brain.live_reply` | Whether a reply is read as it is written and sent as consecutive messages, default `true`: a turn with no tool to call is asked as a stream, its text is cut where a sentence or a paragraph ends — never mid-word, at most 1,000 characters a piece — and each piece after the first follows a typing indicator and the presence pause, never shorter than one refill period of `telegram.message_rate` plus 250 ms. A stream that fails before its first piece answers with the fixed fallback; one that fails later stops on what was sent. Off, every reply is generated whole and sent once. A turn with a tool to call and a turn with nothing to answer are asked whole either way, so a reply is read while it is written only while the bot ships no tool catalog ([EVENT_FLOW § A reply sent while it is written](EVENT_FLOW.md#a-reply-sent-while-it-is-written), `RULE-CONTENT-09`). |
| `telemetry_enabled` | Enables `/metrics`, `/health` and `/ready` (default `true`); `telemetry_enabled=false` disables them, which also fails the container health check. |
| `metrics_bind` | HTTP endpoint address, default `127.0.0.1:9090`; `host:port` with an IPv6 host in brackets and a port in 1–65535, checked whether or not telemetry is enabled. The endpoint carries no authentication: `/metrics`, `/health` and `/ready` answer anyone who can reach the port, so a non-loopback bind (`0.0.0.0:9090`) is for a scraper on a network you trust, never the public one ([Deployment § Health check](DEPLOYMENT.md#health-check), [Runtime § Health endpoint](RUNTIME.md#health-endpoint)). |

Omitted keys keep built-in defaults, and `config.base.json` carries exactly those defaults; a mode file carries only its
overrides. Unknown keys are rejected by path, so a typo never silently takes a default — including the `tts` section an
earlier build parsed and never read: speech's settings are the `voice` section.

## Validation

The loader rejects invalid JSON, wrong types, missing required credentials, and out-of-range values. An integral setting
must be written as a whole number that fits its type: `1.9`, `1e100` and `4294967297` are rejected by name instead of
being truncated or wrapped into a plausible value, and one that is not a number at all fails the same way. Rate limits
require both `burst` and `refill_per_sec`, and both must be positive. A proxy must be a supported share link with
`server` and a valid port; MTProto also requires `secret`. A provider endpoint and `http_mock.endpoint` are HTTP(S) base URLs
with a host and without userinfo, query, fragment, whitespace, control bytes or a trailing slash — userinfo is rejected
because the resolved configuration is logged. `metrics_bind` is `host:port`, an IPv6 host in brackets, with a port in
1–65535. `llm.system_prompt` must be non-empty; both provider arrays hold 1–8 entries, each with a unique lowercase name, a
non-empty model, a valid endpoint and a key carrying no control byte; an embedding provider's optional dimension is a
positive whole number and a chat provider's is a configuration error. An entry's optional `daily_token_cap`,
`daily_cost_micros`, `input_cost_micros_per_mtok` and `output_cost_micros_per_mtok` are whole numbers `>= 0`, the
last two integer micro-units per million tokens, and are checked while the document is still JSON. `llm.tools.max_rounds` is a whole number in
`1..16`, and a non-empty `llm.rerank_endpoint` is the same base URL rule as a provider endpoint with a non-empty
`llm.rerank_model`. A legacy endpoint, model or embedding key is refused with its array replacement named. `storage.path` must be non-empty and
`storage.retention_days`/`storage.trace_retention_days` positive; `facts.min_confidence` must be in `0..1`;
`quiet_hours.start`/`end` must be `HH:MM` with a real time of day and two ends that differ; `proactive.cooldown_hours`,
`proactive.daily_budget`, `presence.chatting_window_min` and `presence.deferred_max_age_hours` are whole numbers `>= 0`;
`media.max_file_bytes`, `media.voice_max_seconds`, `media.max_image_bytes` and `media.description_max_chars` are whole
numbers `>= 1`, and a non-empty
`media.transcription.endpoint` is the same base URL rule as a provider endpoint — an empty one is hearing's off switch and
has no shape to check, and it is the only state in which `media.transcription.model` may be empty. `image.endpoint` is
the same base URL rule as a provider endpoint, and `image.workflow_dir` and `image.output_dir` must be non-empty and carry
no control byte, because both are logged. `voice.endpoint` must be `tcp://host:port` with a DNS name or IPv4 host and a
port in 1–65535, `voice.engine` must be `piper`, `voice.max_chars`, `voice.cache_max_entries` and
`voice.cache_max_bytes` whole numbers `>= 1`, and a non-empty `voice.cache_dir` free of control bytes, because it is
logged. `web.fetch_timeout_sec`, `web.max_body_bytes` and `web.dedup_minutes` are whole numbers `>= 1`, and every
`web.feeds` entry a public HTTPS address — `https://` with a DNS name or IPv4 host, an optional port in 1–65535, and no
userinfo, whitespace or control bytes — whose host is neither the loopback nor an IPv4 literal outside the globally
routable space, named by its index and never echoed. Every `mcp.servers` entry has a non-empty unique
`name` with no control byte and the `http` or `stdio` transport. An `http` entry needs an `http://` or `https://`
endpoint with a host and no userinfo, whitespace or control bytes, a `headers` map whose names are non-empty tokens
without a colon, whitespace or control byte and whose values carry no control byte, and no stdio key. A `stdio` entry
needs a non-empty `command` with no control byte, an `args` list whose entries carry no control byte, an `env` map
whose names are non-empty tokens without `=` or whitespace and whose values carry no control byte, and no http key.
Both have whole-number `connect_timeout_sec` and `call_timeout_sec` in `1..60` and `1..600`; a refusal names the entry
by its index and never echoes a value. Each file is capped at 1 MiB: a larger one is a `config_read_fail` before it is read, as is one the process cannot allocate. Validation
messages name the setting and never the value — `telegram.phone` is checked for its shape (`+` then 5–15 digits, the
first not zero) and is never echoed.

`app::load_config(argv)` selects the config path in this order:

1. `--config <path>` or `--config=<path>`
2. `SMLQ_CONFIG_PATH`
3. `./config.json`

`config.base.json` carries the container paths (`/var/lib/smlq/...`); the local templates override them with
`data/` paths, so a host or development-container run writes into the checkout. A missing configuration file aborts
startup because credentials have no built-in defaults.

## How the file is read

The whole surface is `core::Config` ([lib/core/include/core/config.hpp](../lib/core/include/core/config.hpp)): one
section header under `core/config/` each, parsed and validated beside its struct in `lib/core/src/config/`. The sections
are `telegram`, `llm` (with `use_mock`), `http_mock`, `storage`, `facts` and `brain`, `quiet_hours`, `proactive`,
`presence`, `media`, `image`, `voice`, `web`, `mcp`, `logging`, `telemetry_enabled` and `metrics_bind` — that is the
whole surface.

`core::parse_config` uses nlohmann's `..._WITH_DEFAULT`, so the defaults are the struct initialisers, and it does three
more things before the graph is built. It rejects an unknown key by its dot path (`unknown key 'telegram.nmae'`,
`config_invalid`) instead of letting nlohmann skip it into a silent default — which also covers a key an earlier build
read, so a removed setting fails the start by name; the five `llm` keys the provider arrays replaced name their
replacement instead. It checks the values the decoder would otherwise take at face value
— an integral setting written as a float or past its C++ type, an endpoint carrying userinfo, a `metrics_bind` with no
usable port — while the document is still JSON, so the message names the key; the two addresses are `core::Endpoint` and
`core::MetricsBind`, types that cannot be built from rejected text. And it runs `validate_config`, whose messages name
the setting and never the value (credentials, `telegram.phone`, `telegram.proxy`, `telegram.tdlib_db_key`).

`core::load_config_file` refuses any file past the documented ceiling (`core::kMaxConfigFileBytes`) rather than filling
the heap to find out, and reports an allocation failure as a config error instead of letting it exit 3.
`app::load_config` validates even the built-in defaults, so a missing `./config.json` fails closed on `telegram.api_id`
instead of starting without credentials. A config error is reported on the console at `Critical` with exit code 1,
before the file sink is trusted.

The defaults are pinned by tests, not by convention: `config_test.cpp` asserts every default against the literals
[§ Keys](#keys) documents, and asserts that `config.base.json` carries those defaults key for key; the mode templates
are checked instead for resolving their base and failing only on their credential placeholders, the production
template's `telegram.tdlib_db_key` placeholder among them. `app/config.base.json` and the `app/*.json.example`
templates are the files the table describes.

## What a reload applies

The running bot watches the file it was started with — the mode override that names the base, not the base itself — and
applies the part of an edit that has a safe apply path. Everything else is **restart-only**: the key is named in one
`Info` line and the running value stays, so an operator never believes a change took effect when it did not.

| Setting | On reload |
|---|---|
| `llm.system_prompt` | Applied: the reply asks its source on every generation, so the next reply is the new persona |
| `logging.level` | Applied: the one level setter on the logger, so both sinks filter at the new threshold from the next record on |
| every other key | Restart-only — refused with one `Info` naming the key |

The provider arrays are restart-only as well: the composition root built the clients and their ordered lists once, so a
reload names `llm.providers` or `llm.embedding_providers` and the running lists stay. A key joins the reloadable set —
this table, the applied branch in [`app/src/config_reload.cpp`](../app/src/config_reload.cpp) and its test — only when
its consumer has a safe apply path:
a setter that can be swapped while the bot runs, without rebuilding the graph or reopening a resource, and that is safe
under concurrent use. A resource opened once at start-up (the log file, the TDLib session, the HTTP transport) has none,
so its key is restart-only until a phase gives it one. The replacement goes through the same `core::load_config_file`
the start-up used, so a file that fails the read, the parse, the unknown-key check or any validation rule changes
nothing and one `Error` with `config_reload_failed` names the rule that broke — the setting, never its value.
`config_reload_total{result}` counts the attempts ([RUNTIME § Live reload](RUNTIME.md#live-reload)).

## Adding a setting

A setting is never added before the feature that reads it — the `tts` and `image` sections an earlier build parsed were
removed unread (`llm` returned with the Alpha 2 client that reads it, `storage` with Memory, `image` with the Photos
phase's image generator, and speech as the `voice` section with the Voice phase's synthesizer). New setting, all in one
change: add the field to its section struct in its header under `core/config/` (one per section, e.g.
[`telegram.hpp`](../lib/core/include/core/config/telegram.hpp); its initialiser is the default), its entry in the
section's `NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT` macro, its key in the section's key table and its rule in
the section's validator (all in `lib/core/src/config/<section>.cpp`) — a section whose values are text the operator
writes, like `HH:MM` or a proxy link, decodes them in its own parser instead of the macro, so a typo is refused by key
while the document is still JSON — its default in `config.base.json` and, only where that mode's value differs, in a
mode template, the row in the table above, and the default in `config_test.cpp` — which pins every default against this
document's literal and asserts that `config.base.json` carries it. The TDLib session database key
`telegram.tdlib_db_key` is hex, decoded by `core::parse_tdlib_db_key`; the session directory is made owner-only through
`platform::ensure_private_directory`, never `std::filesystem::create_directories` directly. A new setting is
restart-only on a reload until its consumer can be swapped safely and it joins the table in
[§ What a reload applies](#what-a-reload-applies). A model provider is an entry of `llm.providers` or
`llm.embedding_providers`, not a section of its own: its `name`, `endpoint`, `api_key`, `model`, embedding-only
`dimension` and optional daily cap and cost fields follow the provider rules in [§ Keys](#keys), and the arrays
replace rather than merge when a mode names one.

## Security rules

Never log or commit Telegram API hashes, phone numbers, QR login links, login codes, 2FA passwords, TDLib database keys,
proxy secrets, or SOCKS credentials. Logs may state whether a key is set and may identify a proxy only as
`server:port (kind)`.

A secret is validated once at startup and then wiped by each owner that holds a copy — the channel's config copy in its
destructor, the app's `core::Config` through `app::wipe_config_secrets` (the provider arrays' `api_key` strings are
wiped there too, while each client holds its own `platform::SecretString`), the provider secret itself in its
`platform::SecretString` — while TDLib keeps the values it was handed for the session. The validation of
`telegram.tdlib_db_key` checks the key's shape only, on the hex text (`core::is_tdlib_db_key_hex`), and never builds
its bytes: the one decode is the channel's, straight into the `platform::SecretString` it wipes. What
`core::parse_config` frees unwiped is recorded in [DEBT.md](DEBT.md).

Only the owner and saved Telegram contacts can message the bot. The contact list follows Telegram live and is rebuilt
after re-authorization. Outgoing messages are limited to Telegram's 4096-character boundary; longer replies are split
into consecutive messages, while empty or attachment-bearing commands are rejected whole.

For QR, phone-code, proxy, and session-at-rest procedures, see [Deployment](DEPLOYMENT.md).
