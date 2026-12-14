# smlq_sfw Roadmap

What is delivered, and the rule that keeps delivery and speculation apart. Each delivered phase was one release with one major feature; the last, Release, is below, and the remaining `todo/` items are standalone tasks rather than phases.

## Delivered

**Alpha 1** — QR / phone / 2FA login, the receive loop, the husband + contacts filter, typing + the natural delay, the ordered shutdown and the `/health` + `/metrics` baseline.

**Alpha 2** — LLM replies through llama.cpp (`core::llm::ILLMClient` as a query, `lib/infra/llm`, the reply handler (`brain::TurnHandler` since Presence); the echo retired from production).

**Memory** — the durable conversation in one SQLite file (`core::IMemoryStore`, `lib/infra/storage`), the bounded recent window built into the reply prompt, one reply per burst, and nightly retention ([MEMORY.md](MEMORY.md)).

**Recall** — older messages embedded by a dedicated llama.cpp server, the `embeddings` table, and the similar ones of the chat in the reply prompt behind a 2,200-token section ([MEMORY.md § Recall](MEMORY.md#recall)).

**Facts** — stable facts about the husband with confidence and provenance: the `facts` table and its `(chat_id, key)` upsert, one extra bounded extraction after each reply, and the facts at or above `facts.min_confidence` back in the reply prompt behind a 600-token section ([MEMORY.md § Facts](MEMORY.md#facts)).

**History import** — the past learned from a Telegram JSON export: `--import-history` imports it into the conversation store before the channel starts, 500 records to a transaction with the `import_cursor` that resumes an interrupted run, keyed by the file's content hash so a rerun writes nothing, and a quarantine for the records it cannot read ([MEMORY.md § History import](MEMORY.md#history-import)).

**Personality** — the style is an approved, versioned profile instead of a setting that drifts: `--approve-personality` redacts and appends a version, the reply reads the newest one and the prompt carries its persona and style examples, and the reply is rendered with the character's typos on the way out ([MEMORY.md § Personality](MEMORY.md#personality), [§ Human typos](MEMORY.md#human-typos)).

**Live reload** — the running bot watches the file it was started with: a valid edit is applied after a 250 ms quiet window without a restart — the system prompt reaches the next reply and the log level its setter — and every other changed key is named once as restart-only, while a replacement that fails validation changes nothing ([CONFIGURATION § What a reload applies](CONFIGURATION.md#what-a-reload-applies), [RUNTIME § Live reload](RUNTIME.md#live-reload)).

**Mood** — a bounded emotional state per chat: three components in `mood_state`, a deterministic return to the neutral baseline on the injected clock, one bounded model proposal after the reply that the engine clamps, and the label back in the reply prompt as the pick of the approved style examples and a 300-token guidance section ([MEMORY.md § Mood](MEMORY.md#mood)).

**Initiative** — she writes first, within bounds: one `brain::ProactivePolicy` for every producer (a six-hour cooldown, two messages per local calendar day, the shared `quiet_hours` window with `proactive.ignore_quiet_hours` as the owner's override), the minute tick that publishes one `ProactiveIntentEvent` when it allows one, and the turn's one lane, which turns an allowed intent into one message through the reply's own `brain::TurnPipeline` — suppressing the occurrence instead of retrying it when he is talking, when the text would repeat her own last word, or when the model could not answer, with `proactive_sent_total` and `proactive_suppressed_total{reason}` telling the two apart ([Event flow § The proactive turn](EVENT_FLOW.md#the-proactive-turn), [CONFIGURATION § Keys](CONFIGURATION.md#keys)).

**Presence** — she knows whether she is awake, and a message that arrives while she sleeps is answered when she wakes: one
derived `brain::IActivityEngine` (`sleeping`, `idle`, `chatting`) over the shared `quiet_hours` window and
`presence.chatting_window_min`, the same engine the proactive policy asks for the night, and a durable `deferred_turns`
queue that stores a sleeping message and resumes it when the window ends — one turn per chat, a newer message
superseding it, an age past `presence.deferred_max_age_hours` expiring it, and a store failure answering immediately so
the queue never costs a reply ([Event flow § The deferred turn](EVENT_FLOW.md#the-deferred-turn), [MEMORY § Schema](MEMORY.md#schema), [CONFIGURATION § Keys](CONFIGURATION.md#keys)).

**Hearing** — she listens: a voice note from the husband is accepted by the channel under the media caps and only with a
configured speech server (`RULE-CHAT-13`), its bytes are downloaded through `IChannelQueries::download_media` and
transcribed by `infra::speech::SpeechTranscriber` behind `core::media::ITranscriber` — digest-cached, one retry,
transient only — and the transcript is answered as if it were typed: `TurnPipeline` asks for it before building
anything, the prompt renders it as a typed field with a `[voice note 42 s] ` provenance line, and it is published as
`MediaTextEvent` before the prompt so the store keeps it beside the message and Recall reaches it later. A note that
cannot be heard is one `Warn` and the fixed `не расслышала, повтори?`
([LLM § Hearing: the speech client](LLM.md#hearing-the-speech-client), [MEMORY § Prompt](MEMORY.md#prompt)).

**Seeing** — she sees: an image from the husband — a photo, a sticker, a video note by Telegram's thumbnail of it — is
accepted by the channel only with vision on and under `media.max_image_bytes` (`RULE-CHAT-14`), its bytes are downloaded
through the same `IChannelQueries::download_media` and described by `infra::llm::LlamaDescriber` behind
`core::media::IImageDescriber` — the reply server and its projector, digest-cached, one retry under a 30 s deadline —
and the description is answered as a typed field behind a `[photo]`, `[sticker]` or `[video note]` provenance line,
published as `MediaTextEvent` before the prompt so the store keeps it beside the message and Recall reaches it later;
the message's own text stays empty, so neither tail reads a description as his words. An image that cannot be described
is one `Warn` and the fixed `не расслышала, повтори?`
([LLM § Seeing: the describer](LLM.md#seeing-the-describer), [MEMORY § Prompt](MEMORY.md#prompt)).

**Live replies** — a reply that appears while it is written: `ILLMClient::generate_streaming` reads one completion as
server-sent events behind three deadlines — the first chunk in 30 s, 20 s of silence and 120 s in total, one attempt
and no retry — and with `brain.live_reply` on (the default) `TurnPipeline` streams a turn with no tool to call, cuts
the text where a sentence or a paragraph ends — never mid-word, at most 1,000 and at least 40 characters a piece —
and sends each piece as its own message behind a typing indicator and the presence pause, never an edit; a stream that
fails before its first piece answers with the fallback and one that fails later stops on what was sent. A turn with a
tool to call is asked whole — every turn of a build that ships a catalog, until a streamed tool call can be read
(`RULE-CONTENT-09`, [LLM § Streaming](LLM.md#streaming), [Event flow § A reply sent while it is
written](EVENT_FLOW.md#a-reply-sent-while-it-is-written)).

**Tools** — she acts: the model asks for a typed tool in the native payload and `brain::ToolRunner` runs one bounded loop
— four rounds, four calls a round, 1,000 tokens of results, 10 s a call and 90 s a message — through the seven providers
of `domains/tools` behind the injected `core::IToolExecutor`: `list_chats`, `view_messages_around`, `search_messages`,
`search_chats`, `react_with_emoji`, `remember_note` and `search_notes`. A catalog that fits the prompt's exposure bound
is offered whole; one over it is retrieved, never truncated — `find_tools` states the intent, `brain::ToolIndex` embeds
the catalog and the best three are exposed for the next round, while a failed build exposes every tool so a reply never
waits on the embedder ([Event flow § The intake turns a request into a
turn](EVENT_FLOW.md#3-the-intake-turns-a-request-into-a-turn), [MEMORY § Prompt budget](MEMORY.md#prompt-budget),
[DOMAIN_BOUNDARIES § The tool contract crosses as a query](DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query),
[RUNTIME § Health endpoint](RUNTIME.md#health-endpoint), and the notes in [MEMORY § Notes](MEMORY.md#notes)).

**Photos** — she takes a picture: `take_photo` is the husband's alone (`RULE-CONTENT-08` — authorised by the sender's
identity from the message and never by the text, so a contact's and a proactive request are refused with the rule named),
answers the turn at once and runs the job on the pool: `core::ICharacterSpec::assemble(scene)` gives the identity core
plus the scene modules of the specification the build embedded (`infra::character_spec`), one bounded side call
engineers the positive and negative prompt from the brief, the conversation and the request, `infra::comfy::ComfyClient`
renders one job from the `portrait_v1` template under `RULE-RATE-10`'s caps and writes `photo_<trace_id>.png` under
`image.output_dir`, the describer inventories the picture and a second side call judges it — a rejected picture
re-engineers the prompt, three attempts per job, and the accepted one leaves as a `SendPhotoCommand` for the channel to
upload ([LLM § Drawing: the character brief](LLM.md#drawing-the-character-brief),
[§ Drawing: the image generator](LLM.md#drawing-the-image-generator), [§ Drawing: the photo](LLM.md#drawing-the-photo),
[Event flow § 4. The channel executes the reply](EVENT_FLOW.md#4-the-channel-executes-the-reply)).

**Voice** — she speaks: on the husband's request alone (`RULE-CONTENT-08`, the photo's rule — authorised by the sender's
identity and never by the text, so a contact's and a proactive request are refused with the rule named)
`record_audio` bounds the model's words by `voice.max_chars`, asks `core::media::ITTSClient` for them and answers once
the note exists; `infra::speech::WyomingTtsClient` speaks the Piper container's Wyoming protocol over TCP, encodes the
PCM to OGG/Opus in process with libopus and libogg, and keeps each note in a content-keyed cache under `voice.cache_dir`
— the SHA-256 of the engine, the version the service names, the voice, the speed and the text — within two bounds and
across restarts, every cache failure one `Warn` and an uncached note; the note leaves as a `SendVoiceCommand`, and the
channel writes it under the session's `outbox` for TDLib to upload as a voice note, never a document, removing the file
however the send ends and recording what she said under the voice kind
([LLM § Speech: the synthesizer](LLM.md#speech-the-synthesizer), [§ Speech: the record_audio tool](LLM.md#speech-the-record_audio-tool),
[Event flow § 4. The channel executes the reply](EVENT_FLOW.md#4-the-channel-executes-the-reply),
[CONFIGURATION § Keys](CONFIGURATION.md#keys)).

**Web** — she discusses public content the operator allows: an allowlisted fetch of the configured RSS feeds and
explicit HTTPS pages becomes a bounded, deduplicated `web_documents` row, split into overlapping chunks and embedded
once each, and every turn retrieves the chunks matching the recall query's own embedding — or, when it retrieved none,
the newest three documents — into a 2,000-token prompt section whose every entry is passive data inside the turn's
nonce fence, never a system instruction ([MEMORY § Prompt](MEMORY.md#prompt),
[Event flow § A web document](EVENT_FLOW.md#a-web-document)).

**Contacts** — Telegram's state changes through one owner-command seam: `core::IChannelManagement` in `channel_tg`'s
`management/` area, with the contacts (`getContacts`/`getUser`, `addContact`, `removeContacts`, `importContacts`), the
account's own block list and the profile (`setUsername`, `setBio`, `setProfilePhoto`) each one bounded request, and one
`ConfirmationGate` in front of them all — the owner check, an idempotency key whose row a retry answers from, a
five-minute nonce for a destructive or privileged operation, and one audit row claimed before the operation and finished
after it. A value Telegram would refuse is `invalid_operation` before anything is sent, and no phone number, username,
bio or file path reaches a log line or a row; the per-method throttle shares RULE-RATE-06's flood pause
([Event flow § The owner command](EVENT_FLOW.md#the-owner-command), [Memory § Schema](MEMORY.md#schema),
[RULE-ACCESS-08](DOMAIN_RULES.md)).

**Messages** — she manages a chat's messages and the account's own files on the same owner command: `pin_message`,
`delete_messages`, `edit_message_text`, `forward_messages` and `send_message`, each acting inside the chat the command came
from — the gate refuses another chat before a nonce or a row — with the destructive three confirmed and the reversible two
on the one command; and the account's files, one upload into Telegram's store (`preliminaryUploadFile`) and one download
back as bytes (`getFile` with the `downloadFile` it starts), bounded by the media caps before anything moves, audited like
every operation, and counted in `media_transfer_bytes{direction}` — the bytes never ride the bus and never reach Brain
([Event flow § The owner command](EVENT_FLOW.md#the-owner-command), [RULE-ACCESS-08](DOMAIN_RULES.md)).

**Groups** — she works with groups and channels on the same owner command: `join_chat` and `leave_chat` on the one word,
`create_basic_group_chat` and `create_supergroup_chat` behind the confirmation — a creation's row naming `chat:0`, the id
Telegram assigns — and a public chat found first through `search_public_chats`; a member is muted or banned with
`set_chat_member_status`, confirmed like every destructive call and refused for the husband or for a chat the account does
not administer before any request. A group's message is answered only behind `telegram.answer_groups` (off by default), so
a broadcast is never an accident; the five are counted in `group_ops_total{op,status}` and the four memberships in
`group_membership_changes_total` ([Event flow § The owner command](EVENT_FLOW.md#the-owner-command),
[RULE-ACCESS-08](DOMAIN_RULES.md), [RULE-CHAT-12](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered)).

**MCP** — configured MCP servers contribute tools without an MCP type reaching Brain: `core::IMcpClient` lists and
calls them, `infra/mcp` speaks JSON-RPC 2.0 over the shared HTTP transport or one child process, and
`tools::McpToolProvider` refreshes at most once a minute and merges `mcp__<server>__<tool>` into the one catalog under
the name, schema and three bounds, with a failed refresh keeping that server's tools and a down server removing only its
own; the result is untrusted tool data capped at 8 KiB, and no MCP failure fails the start, the channel or a reply
([Event flow](EVENT_FLOW.md), [Domain boundaries § The tool contract crosses as a query](DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query),
[RULE-ACCESS-10](DOMAIN_RULES.md#access--who-may-interact)).

**Release** — the production deployment of all of it: the reviewed `on_wfd__release` workflow builds the pinned base
image and Release binary through the shared build and sanitizer workflows, runs format/tidy, tests, `make smoke`,
`make ci-docker-check` and the dependency/model hash report, and waits on the `release` environment before the image
push and publication; every Compose service has a health check, only the bot waits on the services it calls, and CPU
and GPU profiles are exclusive; the SLO dashboard covers uptime, end-to-end latency, per-service availability and
errors, MCP, the lanes and queues, Initiative's suppression, memory search, the TTS cache, storage size and backup age;
and the runbook covers QR re-authentication, model replacement, backup restore, migration, service failures, disk
pressure and rate-limit incidents ([Deployment](DEPLOYMENT.md), [Docker Compose](DOCKER.md#observability-profile),
[Runtime](RUNTIME.md#health-endpoint)).

The flow is [Event flow](EVENT_FLOW.md), the reply's request and acceptance are the [LLM reply contract](LLM.md#the-reply-contract), and the rules are cataloged by `RULE-*` ID in [DOMAIN_RULES.md](DOMAIN_RULES.md). A delivered phase's plan is removed once its lasting decisions have a home in `docs/`: the bounded prompt and the conversation store now live in [MEMORY.md](MEMORY.md), Recall's embeddings and semantic section in [MEMORY.md § Recall](MEMORY.md#recall), the facts' store, extraction and prompt section in [MEMORY.md § Facts](MEMORY.md#facts), History import's command and cursor in [MEMORY.md § History import](MEMORY.md#history-import), Personality's profile, engine and typos in [MEMORY.md § Personality](MEMORY.md#personality), Live reload's watcher, reloadable set and thread in [RUNTIME § Live reload](RUNTIME.md#live-reload) and [CONFIGURATION § What a reload applies](CONFIGURATION.md#what-a-reload-applies), Mood's state, engine, proposal and prompt section in [MEMORY.md § Mood](MEMORY.md#mood), Initiative's policy, intent and turn in [Event flow § The proactive turn](EVENT_FLOW.md#the-proactive-turn) and [CONFIGURATION § Keys](CONFIGURATION.md#keys), and Presence's activity state, sleep gate and deferred queue in [Event flow § The deferred turn](EVENT_FLOW.md#the-deferred-turn), [MEMORY § Schema](MEMORY.md#schema) and [CONFIGURATION § Keys](CONFIGURATION.md#keys), Hearing's transcription client, transcript field and fallback in [LLM § Hearing: the speech client](LLM.md#hearing-the-speech-client) and [MEMORY § Prompt](MEMORY.md#prompt), and Seeing's describer, description field and fallback in [LLM § Seeing: the describer](LLM.md#seeing-the-describer), [MEMORY § Prompt](MEMORY.md#prompt) and [RULE-CHAT-14](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered), Live replies' stream, cuts and
delivery in [LLM § Streaming](LLM.md#streaming) and [Event flow § A reply sent while it is
written](EVENT_FLOW.md#a-reply-sent-while-it-is-written), and Tools' loop, exposure, retrieval and notes in [Event flow §
The intake turns a request into a turn](EVENT_FLOW.md#3-the-intake-turns-a-request-into-a-turn), [MEMORY § Prompt
budget](MEMORY.md#prompt-budget), [MEMORY § Notes](MEMORY.md#notes) and [DOMAIN_BOUNDARIES § The tool contract crosses as a
query](DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query), MCP's contract, transports and provider in
[DOMAIN_BOUNDARIES § The tool contract crosses as a query](DOMAIN_BOUNDARIES.md#the-tool-contract-crosses-as-a-query),
[Event flow](EVENT_FLOW.md) and [RUNTIME § Health endpoint](RUNTIME.md#health-endpoint), Photos' brief, generator and photo tool in
[LLM § Drawing: the character brief](LLM.md#drawing-the-character-brief), [§ Drawing: the image generator](LLM.md#drawing-the-image-generator)
and [§ Drawing: the photo](LLM.md#drawing-the-photo), and Voice's synthesizer, cache and tool in
[LLM § Speech: the synthesizer](LLM.md#speech-the-synthesizer) and [§ Speech: the record_audio tool](LLM.md#speech-the-record_audio-tool),
Web's allowlisted ingestion, chunks and prompt section in [Event flow § A web document](EVENT_FLOW.md#a-web-document)
and [MEMORY § Prompt](MEMORY.md#prompt), and Contacts' seam, nonce and rows in [Event flow § The owner
command](EVENT_FLOW.md#the-owner-command) and [MEMORY § The management audit](MEMORY.md#the-management-audit), and Messages' five message operations and two file
transfers and Groups' membership operations, its member status and the group-answering switch in [Event flow § The owner
command](EVENT_FLOW.md#the-owner-command), [RULE-CHAT-12](DOMAIN_RULES.md#chat--which-inbound-messages-are-answered) and
[CONFIGURATION § Keys](CONFIGURATION.md#keys).

## Planned phases

No planned phase remains: Release closed the last one. Presence landed before Tools, so the tool loop and the live-reply
chunks are stages of the one pipeline the deferred path already runs through instead of three copies, and Tools'
retrieval is a stage of that loop rather than a second path. The standalone tasks still under `todo/` are not phases and
do not open a new one.

## Retrieval backlog

The memory-retrieval ideas. The ones that need no phase of their own change mechanics the Memory, Recall and Facts
phases already delivered, so each is one standalone task and one commit. The rest were delivered with the phase that
owns them, and the table names where each landed.

| Task | Change | Lands |
|---|---|---|
| `123` | A low-information turn skips the recall embedding and section | [Memory](MEMORY.md#recall) |
| `124` | A recalled message is read with its neighbouring turns | [Memory](MEMORY.md#recall) |
| `125` | A short follow-up is rewritten into a standalone query before retrieval | [Memory](MEMORY.md#recall) |
| `126` | The fact extraction sees the keys it already has and reuses them | [Memory](MEMORY.md#facts) |
| `145` | Recall reranks its top cosine candidates before it expands the dialogue windows | [Memory](MEMORY.md#recall) |
| `128` | A note is stored and found by keyword or meaning | [Tools](MEMORY.md#notes) |
| `129` | `remember_note` and `search_notes` | [Tools](MEMORY.md#notes) |
| `130` | A transcript or description is stored and searchable | Hearing, Seeing |
| `131` | The character spec is an identity core plus scene modules | [Photos](LLM.md#drawing-the-character-brief) |
| `132` | Web documents are chunked and the turn retrieves the best | Web |

## How the tree grows

Each phase adds its module where it is read, and the layers stay the four in
[Domain boundaries](DOMAIN_BOUNDARIES.md). Inside them the map is fixed by the plans:

- **`core`** — only contracts that cross a boundary: `IMemoryStore`, `IAuditStore`, `IDeferredTurnStore`, `ILLMClient`,
  `IChannelQueries`, `IChannelManagement`, `IToolExecutor`, `ToolCatalog`, `IMcpClient`, `ICharacterSpec`, the media
  and speech queries, and the events and commands on the bus, `TurnRequestEvent` among them.
- **`infra`** — one module per external system: `telemetry`; `http` (the shared transport and worker, promoted by
  hearing); `llm` (the llama.cpp model server: chat, embeddings, vision, streaming);
  `storage` (the one SQLite database and its migrations); `speech` (Piper and Whisper); `comfy` (ComfyUI); `web`;
  `character_spec` (the embedded identity and scene brief); `mcp` (the external MCP servers).
- **`domains`** — `channel_tg`, `brain` and `tools`. Each domain's `src/` tree is an ordered ladder; a feature's new
  area is a new directory in the list. `tools` owns the registry, the validation, the providers and the execution;
  Brain's own seams (the turn pipeline, the prompt builder, the character engines, the tool runner and index, the
  deferred scheduler) live in `brain/`, never in `core`.
- **`app`** — the composition root: `app/src/wiring/` builds each subsystem — including the turn intake that
  translates the bus triggers into the one turn event, the tools factory and the MCP client — and `runtime.cpp` owns
  the lifecycle and the deferred tick.

A module arrives with the phase that first calls it: no phase creates a module, a service or a setting ahead of the
code that reads it.

## Beyond the plans

Named as future, with no phase of their own:

- **Discord** — a later addition to the Telegram channel. It has no plan yet, and by the rule below nothing of it lands before one does.
- **Inbound OpenAI-compatible proxy** — the character reachable from another client, with its own authentication, streaming and session isolation. Deliberately unplanned: it is a second product surface, not a feature of the bot.
- **Memory debug UI** — a desktop or authenticated web view over memory, prompts and tool traces, worth planning only once memory holds real data.
- **Full video-frame analysis** — a video note is understood by its thumbnail today; frames need a media dependency and a pipeline no phase requires yet.
- **Authenticated web search** — a search API beside the allowlisted ingestion ([Event flow § A web document](EVENT_FLOW.md#a-web-document)), a different contract from a configured source.
- **PostgreSQL 16 + pgvector** — the migration seam `IMemoryStore` keeps open behind SQLite, taken when the scaling trigger is reached and recorded as an explicit ADR ([Memory](MEMORY.md) and [Deployment](DEPLOYMENT.md)).
- **Cross-section context packing** — the builder already passes a section's leftover budget to the later sections; a ranked, diversity-aware pool needs a vector per item and would break the whole-message and whole-fact cuts, so it waits for a prompt census that shows the caps bind.
- **A recall score floor** — a threshold without the observed distribution would silently drop relevant memory; task 123's `memory_search_top_score` records it, and the floor follows only if the data says so.
- **A prompt archive for generated photos** — past explicit prompts are the husband's private record and the acceptance loop already retries drift; it waits for a decided privacy and retention rule.
- **Embedding-based fact consolidation** — cosine similarity cannot tell "likes coffee" from "hates coffee"; task 126 reuses the key at extraction instead.
- **A graph interpreter and a durable graph state** — the reply is one typed pipeline and its durable state is rows (`deferred_turns`, and later `pending_confirmations`), not a serialized graph; a node registry, edge predicates and a graph snapshot buy nothing until a second, multi-round interrupt exists.
- **The owner's typed command surface** — the management seam (Contacts' operations, Messages' five message operations and its two file transfers, Groups' four membership operations) is implemented, audited and tested, but nothing in production invokes it yet: the owner's chat command that would reach `IChannelManagement` (and the operations in the model's tool catalog, a change from RULE-ACCESS-09's seven tools) waits for the task that adds a command surface.
- **A conversational confirmation resume** — the owner answering a pending confirmation in chat instead of typing a command; the `pending_confirmations` row ([Memory § Schema](MEMORY.md#schema)) is already the checkpoint, so this waits until the owner's typed command surface exists and exercises it.
- **Mood-coupled availability** — energy shortening the quiet window or slowing the reply pace; it waits until Mood and Presence have data to calibrate against.
- **A networked tool boundary** — `Brain` holds `core::IToolExecutor` today; a future `BusToolExecutor` implements the same interface by publishing `ExecuteToolCommand{trace_id, call_id, chat_id, sender_user_id, timeout_ms, call}` and awaiting `ToolExecutedEvent{trace_id, call_id, result}` over a networked `aw::tobus` transport, with a bounded pending map and `EventTraits<Json>`. `domains/tools` then moves to its own container without a Brain change, and the monolith adds no event type ahead of that phase.
- **MCP server sandboxing** — a stdio server runs as the bot's user, under a container or a seccomp profile once an untrusted server is configured; the argv/env rule is the code boundary today, not the security boundary.
- **MCP authorization flows** — OAuth and token refresh for a remote MCP server; a configured header is the credential now, and a refresh flow waits for a server that needs one.

## Nothing lands ahead of its phase

None of it is in the tree ahead of its phase. The contracts that used to be — an `ILLMClient`, an `IMemoryStore` and a `HttpClient` with every method commented out — had already drifted from these documents (`Task<GenerateResponse>` against `Task<std::expected<GenerateResponse, Error>>`, `HttpClient` against `IHttpClient`) with no compiler to notice, which is the fate of a declaration in a comment. The rule instead: a module, a setting or a service is added by the phase that first calls it — interface, implementation or fake, one behavioural test and its configuration in the same change — and its planned shape lives in the phase plans until then.
