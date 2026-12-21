# Constructor injection and the composition root

A domain class never builds a collaborator. Everything it needs to touch the outside world — bus, telemetry, storage,
LLM / HTTP / TDLib clients, clocks, sleepers, random sources, the filesystem — arrives through the constructor as an
abstraction it owns no knowledge of, and only `app/` decides which concrete object fills each slot. A class that is
wired this way is unit-tested by handing it fakes; nothing else in `lib/` has to be mocked.

## Rules

1. **Constructor only.** Collaborators are `std::shared_ptr<Interface>` or `std::function` parameters, stored as
   members. No `std::make_shared` / `std::make_unique` of a service inside a domain class, no member of a concrete IO
   type (`std::thread`, `prometheus::Registry`, `td::ClientManager`, a socket, a file stream), no default argument that
   constructs a collaborator (`telemetry = std::make_shared<core::ITelemetry>()` hides the decision — `app` passes it).
2. **Abstractions live where they are consumed.** A seam that another domain also implements is a `core` interface
   (`ITelemetry`, `IChannel`, `ILLMClient`; the phase plans under `todo/` name the ones each phase adds). A seam only
   the owning domain swaps — QR renderer, console input, TDLib client, steady clock, sleeper, delay policy — is a
   `std::function` alias or a tiny interface in that domain's `src/`, next to the class that calls it; it never widens
   `core`'s public contract.
3. **Concrete types are created in exactly two places:** the composition root (`app/src/runtime.cpp`,
   `app/src/config_loader.cpp`) and a domain's own public factory that *is* the production wiring for that domain
   (`channel_tg::create_channel`, `brain::create_orchestrator`), which `app` calls. `make_channel(...)` in
   `src/channel/tg_channel_factory.hpp` is the injected constructor; `create_channel` is the one function allowed to
   fill it with `make_td_client`, `print_login_qr`, `console_auth_input`, `create_orchestrator` the one that fills the
   Orchestrator with `NaturalEchoDelay`, `async_sleep` and the real clock, and `tools::create_tool_executor` the one
   that fills the executor with the providers a build ships — so the composition root names neither. The production set
   lives in the domain because it is the only place that knows those types exist, not because the domain may decide
   dependencies.
4. **No ambient state.** A domain class reads no global clock (`std::chrono::*::now()`), no global RNG
   (`std::random_device`, a `static std::mt19937`), no environment variable, no process singleton.
   `telemetry/logger.hpp` is the one sanctioned global: logging is fire-and-forget diagnostics, never a collaborator
   whose behaviour a test needs to observe. `telemetry::Logger` itself is a process-wide sink setup and is initialised
   once by `app::run()`.
5. **Factories over statics.** Where a domain needs a collaborator *later* than construction (TDLib's client must exist
   only after `start()`), the constructor takes a factory
   (`td_client_fn = std::function<std::shared_ptr<ITdClient>()>`), not a static accessor.

## Current seams

| Domain class | Injected |
|---|---|
| `brain::EchoHandler` (via `Handler<T>`; the tests' fixture since Alpha 2) | `IEventBus`, `ITelemetry`, `EchoDelayPolicy` (`NaturalEchoDelay`, chosen by the factory), `sleep_fn` (`async_sleep`, chosen by the factory), `steady_clock_fn` |
| `brain::TurnHandler` (via `Handler<core::events::TurnRequestEvent>`) | `std::shared_ptr<TurnPipeline>` — built once by `create_orchestrator`, so every trigger runs the same stages; the batch key `(chat_id, trigger)` is the orchestrator's, not the handler's |
| `app::wiring::TurnIntake` | `IEventBus` (its two subscriptions); the translation it publishes is `core::events::request_for`, so the class owns the subscription and no rule |
| `brain::DeferredTurnScheduler` (via `IDeferredTurnScheduler`) | `IEventBus` (the one `TurnRequestEvent` per resumed chat), `core::IDeferredTurnStore` (the queue, `infra::storage`, chosen by the composition root), `core::IMemoryStore` (the chat's newest message a due row is compared against), `ITelemetry`, `core::PresenceConfig` (the age bound), `wall_clock_fn`, `sleep_fn` (`async_sleep`, chosen by the composition root), `trace_id_fn` (each resumed turn's fresh trace) |
| `brain::ProactiveEngine` (via `IProactiveEngine`) | `IEventBus` (its one `ProactiveIntentEvent`), `ITelemetry`, `ProactivePolicy` (`create_orchestrator` builds it over `proactive` and the one `IActivityEngine`, which is where the night is defined), the owner's chat id (the husband's, a private chat's id being its user's), `wall_clock_fn`, `local_calendar_fn` (`platform::local_calendar`), `sleep_fn`, `trace_id_fn` |
| `brain::TurnPipeline` | `IEventBus`, `ITelemetry`, `ILLMClient` (`infra::llm::LlamaClient`, chosen by the composition root), `IMemoryStore` (read for the conversation and the prompt's facts, written for the facts it extracts; `infra::storage`, chosen by the composition root), `IPromptBuilder` (`BudgetPromptBuilder`, chosen by the domain factory), `IPromptSource` (the app's holder of `llm.system_prompt`, read on every generation so a reload reaches the next reply), `EchoDelayPolicy`, `sleep_fn`, `steady_clock_fn` (processing time), `wall_clock_fn` (the activity gate's "how long ago"), `IActivityEngine` (the presence state the gate reads), `ReplyStyle`, `FactsConfig`, `brain.live_reply`, the husband's user id and one refill period of the chat's `sendMessage` quota — `telegram.message_rate`, which `create_orchestrator` converts into the floor the pause behind a later piece of a live reply is moved up to (values the root reads from config), `nonce_fn` (`make_random_nonce_fn`, the operating system's draw, chosen by the domain factory: one nonce per turn tags every frame of untrusted text in the prompt), `IToolExecutor` (the tools factory's), `IConfirmationCheckpoint` (the channel's owner-command half, when one exists) and `ITurnTraceWriter` (the app's journal, for `tool_exec` and `confirm_interrupt`) |
| `infra::llm::LlamaClient` | `IHttpTransport` (`CurlTransport`, chosen by the composition root), `LlamaClientOptions` (endpoint, model, the buffered call's and the stream's deadlines, retry delays), the worker thread count |
| `infra::comfy::ComfyClient` | `IHttpTransport` (`CurlTransport`, chosen by the composition root), `ComfyClientOptions` (the `image` section: endpoint, workflow directory, output directory, the call timeouts), `ITelemetry`, the steady clock, the sleeper (`async_sleep`, chosen by the composition root) and the seed function (`make_random_seed_fn`, the module's own production draw) |
| `infra::speech::WyomingTtsClient` | `WyomingConnectionFactory` (`tcp_connections`, chosen by the composition root; a test scripts one), `WyomingTtsOptions` (the `voice` section: endpoint and text bound, the connect timeout and the deadline), `ITelemetry`, the steady clock; one worker thread of its own |
| `infra::character_spec::CharacterSpec` (via `create_character_spec`) | none — its one input is the specification the build embedded; a test hands the class a text of its own |
| `tools::TakePhoto` (via `create_tool_executor`, the `PhotoDeps` parameter) | `IEventBus` (its one `SendPhotoCommand`), `IMemoryStore` (the chat's newest messages a prompt is engineered with), `ILLMClient` (the raw client, not the traced wrapper: the engineering and the verdict are no turn's generation), `ICharacterSpec` (`infra::character_spec::create_character_spec`, chosen by the composition root), `IImageGenerator` (`infra::comfy::ComfyClient`), `IImageDescriber` (`infra::llm::LlamaDescriber`, empty when vision is off — and then the tool is not registered) and the husband's user id (a value the root reads from config) |
| `tools::RecordAudio` (via `create_tool_executor`, the `VoiceDeps` parameter) | `IEventBus` (its one `SendVoiceCommand`), `ITTSClient` (`infra::speech::WyomingTtsClient`, empty when voice is off — and then the tool is not registered), the `voice.max_chars` bound and the husband's user id (values the root reads from config) |
| `tools::Management` (via `create_tool_executor`, the `ManagementDeps` parameter) | `IChannelManagement` (the channel's owner-command half, built when the run has an audit store; its absence registers no management tool) |
| `infra::web::WebContentSource` (via `core::web::IWebContentSource`) | `IHttpTransport` (`CurlTransport`, chosen by the composition root; built only while `web.enabled` is on), `WebSourceOptions` (the `web` section: the feed list, the fetch deadline, the body cap), `ITelemetry`, the steady clock; one worker thread of its own |
| `infra::http`'s `CurlTransport` (via `make_curl_transport`) | `steady_clock_fn` — the two deadlines of a streamed body that libcurl has no option for; the composition root passes the real steady clock |
| `brain::Orchestrator` | `IEventBus`, `ITelemetry` (the runners' lane metrics); the handler set, its priority predicate and its batch key (`create_orchestrator` adds the production one, tests add fakes through `add_handler<T>`) |
| `channel_tg::TgChannel` (`src/channel/tg_channel_impl.hpp`, via `make_channel`) | `IEventBus`, `ITelemetry`, `td_client_fn` (`ITdClient` factory), `qr_renderer_fn`, `auth_input_fn`, `steady_clock_fn` (rate limits, contacts back-off), `trace_id_fn`, `IAuditStore` (the management audit and its pending confirmations on `storage.path`; absent, no management half) |
| `telemetry::Telemetry` | none — it *is* the `ITelemetry` implementation; `create(bind)` is its factory (prometheus types are private to `metrics.cpp`; `HealthState` reading the real clock is correct for an uptime gauge) |
| `telemetry::Logger` | none — process-wide sinks by design (`Logger::Init` / `Shutdown`) |
| `core::parse_config` / `load_config_file` | pure functions over a string / a path (`load_config_file` opens the file itself; it is called from `app` only) |

The one remaining direct environment access in a domain is `platform::ensure_private_directory(tdlib_db_path)` in
`TgChannel::open()` (mode `0700` on POSIX, an owner-only DACL on Windows; a pre-existing directory open to others is
restricted, with a `Warn`): TDLib refuses to start without the directory, the path comes from config, and the channel
tests run it against a temp directory — a `mkdir_fn` seam would be one more parameter to test a one-line call. Add it
only if a test ever needs to make the call fail. The session key (`telegram.tdlib_db_key`: hex in config, bytes to
TDLib) is decoded in `open()` like the proxy link and never logged; a session made under another key is TDLib's 401 on
`setTdlibParameters`, and the terminal message carries the migration step
([DEPLOYMENT.md § Session at rest](DEPLOYMENT.md#session-at-rest)).

`net` does not exist yet, and each later module arrives the same way `llm` (Alpha 2) and `storage` (Memory) did: a
`core` interface and its `infra` implementation land together, by the phase that first calls them, injected like the
table above.

## Blocking calls never run on the pool

**Blocking calls never run on the pool.** `aw::tpl`'s `ThreadPool` executes the channel, the bus and every handler, and
`Task::run` would put a blocking callable on one of its workers: a 45-second curl there holds a coroutine's thread
hostage. `infra::http::HttpWorker` is the pattern for any blocking I/O behind a `core` interface — the adapter owns as
many threads as the concurrency cap allows, runs the call on one of them, and resumes the awaiting coroutine with
`detail::schedule_on_pool`, which lands on the global pool from a foreign thread. The worker joins its threads in its
destructor, so a request in flight at shutdown finishes first, bounded by the transport's own timeout.

## Testing consequence

**Testing consequence:** a domain test never needs a mocking framework. `tests/testing.hpp` of the owning domain
provides the fakes (`FakeTdClient`, `FakeClock`), and a test asserts through surfaces that already exist — the bus, the
recording `ITelemetry`, the fake client's sent-request log — never through a test hook on the production class
([Coding conventions § Testing](CODING_CONVENTIONS.md#testing)).

## The app half

**`app/` is two things under one roof.** `app.hpp` / `app.cpp` is the CLI bootstrap: `run(argv)` answers
`--version`/`--help`, initialises the process logger, loads the config, refuses `--import-history`'s unreadable path and
maps the outcome to the exit codes in [RUNTIME.md](RUNTIME.md#exit-codes). `runtime.hpp` / `runtime.cpp` is the
host-agnostic half: `run_configured(const Config&, ChannelFactory, StopSource&, const RunOptions&)` builds the graph,
imports `RunOptions::import_history` before anything subscribes (the one command a run may carry), runs the graph until
the host's `StopSource` says stop (or a signal, a dead channel or a failed start does) and returns an exit code — no
argv, no logger setup, no process side effect. A TUI, a GUI or a library host includes `app/runtime.hpp` and calls
`run_configured` with its own `StopSource`; the bounded-signal test's `ManualStop` is the existence proof that the seam
works, and `RunOptions::history_importer` is the seam the import tests fill with a fake. `RunOptions::llm` and
`RunOptions::tts` are the same kind of seam for the run's model client and synthesizer — forwarded as `GraphDeps::llm`
and `GraphDeps::tts`, each in place of the client the graph would build — which is how the shutdown test holds a
`record_audio` call across a stop. `RunOptions::config_path` is
where the file it was configured from travels in: `run_configured` starts one watcher thread on it
(`app/src/config_reload.cpp`, [RUNTIME § Live reload](RUNTIME.md#live-reload)), which applies the reloadable part of an
edit — after a 250 ms quiet window, so an edit lands within half a second — and names every other changed key as
restart-only. The composition root is `runtime.cpp`, over the object graph `app/src/wiring/` builds: it is the only
place that links every domain, which the layer rule forbids anywhere under `lib/`.
