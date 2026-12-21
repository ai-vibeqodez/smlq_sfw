/** @file graph.cpp The object graph of one run: telemetry, the bus, the channel, the root's channel-error reaction,
    the LLM client, the image generator and the orchestrator. Built, never started — the lifecycle in runtime.cpp
    starts and stops it. */

#include "wiring/graph.hpp"

#include "core/events/channel.hpp"
#include "core/trace_id.hpp"
#include "brain/tracing_llm_client.hpp"
#include "character_spec/character_spec.hpp"
#include "comfy/comfy_client.hpp"
#include "web/web_content_source.hpp"
#include "http/http_transport.hpp"
#include "llm/llama_client.hpp"
#include "llm/llama_describer.hpp"
#include "mcp/mcp_client.hpp"
#include "platform/local_time.hpp"
#include "platform/secret_string.hpp"
#include "speech/speech_transcriber.hpp"
#include "speech/wyoming_tts_client.hpp"
#include "storage/audit_store.hpp"
#include "storage/backup.hpp"
#include "storage/deferred_turn_store.hpp"
#include "storage/history_importer.hpp"
#include "storage/memory_store_factory.hpp"
#include "storage/turn_trace_store.hpp"
#include "telemetry/logger.hpp"
#include "telemetry/metrics.hpp"
#include "tools/tool_executor.hpp"
#include "wiring/signals.hpp"
#include "wiring/storage_metrics.hpp"
#include "wiring/turn_intake.hpp"

#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {

std::expected<std::unique_ptr<Graph>, int> build_graph(const core::Config& config, ChannelFactory channel_factory,
                                                       const std::shared_ptr<RunState>& state, const GraphDeps& deps) {
    std::shared_ptr<core::ITelemetry> telemetry = std::make_shared<core::ITelemetry>();
    if (config.telemetry_enabled) {
        auto metrics = telemetry::Telemetry::create(config.metrics_bind.str());
        if (!metrics) {
            tel::Critical("app: telemetry init failed [{}]: {}", metrics.error().code_name(), metrics.error().message);
            return std::unexpected(kExitConfig);
        }
        telemetry = std::move(*metrics);
    } else {
        tel::Warn("app: telemetry_enabled=false — no /metrics or /health endpoint, container health check will fail");
    }

    auto graph = std::make_unique<Graph>();
    graph->telemetry = std::move(telemetry);

    aw::tobus::EventBusConfig bus_cfg;
    bus_cfg.on_error = [telemetry = graph->telemetry](std::exception_ptr ep) {
        if (ep) {
            tel::Error("app: bus handler error: {}", describe(ep));
            telemetry->bus_handler_failure();
        }
    };
    graph->bus = std::make_shared<aw::tobus::InProcessBus>(bus_cfg);

    /* The conversation store outlives every bus delivery that writes it: both the writer's callbacks and Brain hold
       a shared_ptr, so an in-flight save cannot outlive the connection. A database this build cannot open or
       migrate stops the start; a later write failure is logged and counted and never blocks a reply. */
    auto memory = infra::storage::create_memory_store(config.storage.path, graph->telemetry);
    if (!memory) {
        tel::Critical("app: conversation database unavailable [{}]: {}", memory.error().code_name(),
                      memory.error().message);
        return std::unexpected(kExitFatal);
    }
    graph->memory = std::move(*memory);

    /* The sleep gate's queue is a second connection on the same file: a schema this build cannot open stops the start
       for the same reason the conversation store's does, and a write failure later is the store's own Error line and
       the gate's one Warn, never a lost reply. */
    auto deferred = infra::storage::create_deferred_turn_store(config.storage.path, graph->telemetry);
    if (!deferred) {
        tel::Critical("app: deferred queue unavailable [{}]: {}", deferred.error().code_name(),
                      deferred.error().message);
        return std::unexpected(kExitFatal);
    }
    graph->deferred = std::move(*deferred);

    /* The debug journal shares the file but not the store's connection: its writer is asynchronous, and a journal it
       cannot open costs the run its traces and nothing else — a Warn, then the bot runs untraced. A host that
       already owns a writer keeps it in place of the file. */
    if (deps.trace_writer) {
        graph->trace_writer = deps.trace_writer;
    } else {
        auto trace_writer = infra::storage::create_turn_trace_writer(config.storage.path, graph->telemetry);
        if (!trace_writer) {
            tel::Warn("app: turn trace journal unavailable [{}]: {} — running untraced",
                      trace_writer.error().code_name(), trace_writer.error().message);
        } else {
            graph->trace_writer = std::move(*trace_writer);
        }
    }

    /* The management audit and its confirmations live in the same file as the rest of the state. This connection is
       the one the channel's management half and the tool factory share: without it the channel has no owner-command
       half and no management tool is registered. */
    auto audit = infra::storage::create_audit_store(config.storage.path, graph->telemetry);
    if (!audit) {
        tel::Critical("app: management audit store unavailable [{}]: {}", audit.error().code_name(),
                      audit.error().message);
        return std::unexpected(kExitFatal);
    }
    graph->audit = std::move(*audit);
    auto parts = channel_factory(graph->bus, config.telegram, graph->telemetry, config.media, graph->audit);
    if (!parts.channel) {
        tel::Critical("app: channel factory returned null");
        return std::unexpected(kExitFatal);
    }
    graph->channel = std::move(parts.channel);
    /* The read side goes to the tool executor and nowhere else: the root holds no query object a turn could call, and
       a channel without one (a fake, never the production factory) registers no channel tool rather than a broken one. */

    /* The channel subscribes to the outbound commands itself; the composition root only owns the process-level
       reaction to a dead channel. */
    graph->channel_errors = graph->bus->subscribe<core::channel::ChannelErrorEvent>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [state](core::channel::ChannelErrorEvent evt) -> aw::tpl::threading::tasks::Task<void> {
            tel::Critical("app: channel terminated trace_id={} error_code={}: {} — shutting down", evt.trace_id,
                          static_cast<int>(evt.code), evt.message);
            int expected = 0;
            state->exit_code.compare_exchange_strong(expected, kExitChannelTerminated);
            state->stop_source->request_stop();
            co_return;
        });

    /* The reply path: the LLM client is the one collaborator the composition root picks for Brain (it depends on
       core::llm::ILLMClient, never on libcurl). libcurl failing to start is a configuration fault, not a crash. The
       primary server's address is needed either way, because the describer and the speech family are built beside it. */
    const auto& reply_setting = config.llm.providers.front();
    const auto reply_endpoint = config.llm.use_mock ? config.http_mock.endpoint.str() : reply_setting.endpoint;
    const auto reply_model = reply_setting.model;
    /* The reranker is off under the double: the WireMock profile answers completions and embeddings, and a rerank is
       fail-open anyway, so a mock run simply keeps cosine order without spending a call on a 404. */
    const bool rerank_enabled = !(config.llm.use_mock ? std::string{} : config.llm.rerank_endpoint).empty();
    std::shared_ptr<core::llm::ILLMClient> llm_client;
    if (deps.llm) {
        llm_client = deps.llm;
    } else {
        auto transport = infra::http::make_curl_transport([] { return std::chrono::steady_clock::now(); });
        if (!transport) {
            tel::Critical("app: libcurl could not be initialised");
            return std::unexpected(kExitConfig);
        }
        infra::llm::LlamaClientOptions llm_options;
        /* The one switch covers both arrays: under the integration profile the double answers completions and
           embeddings alike, while the configured providers keep naming the real servers. The mock needs no credential,
           so a key is left behind there rather than handed to a test double. */
        const auto provider_options = [&config](const core::ProviderConfig& setting) {
            infra::llm::ProviderOptions provider;
            provider.name = setting.name;
            provider.endpoint = config.llm.use_mock ? config.http_mock.endpoint.str() : setting.endpoint;
            if (!config.llm.use_mock) provider.api_key = platform::SecretString{setting.api_key};
            provider.model = setting.model;
            provider.dimension = setting.dimension;
            provider.daily_token_cap = setting.daily_token_cap;
            provider.daily_cost_micros = setting.daily_cost_micros;
            provider.input_cost_micros_per_mtok = setting.input_cost_micros_per_mtok;
            provider.output_cost_micros_per_mtok = setting.output_cost_micros_per_mtok;
            return provider;
        };
        for (const auto& setting : config.llm.providers)
            llm_options.providers.push_back(provider_options(setting));
        for (const auto& setting : config.llm.embedding_providers)
            llm_options.embedding_providers.push_back(provider_options(setting));
        llm_options.rerank_endpoint = config.llm.use_mock ? std::string{} : config.llm.rerank_endpoint;
        llm_options.rerank_model = config.llm.rerank_model;
        llm_options.min_timeout = std::chrono::milliseconds{std::chrono::seconds{config.llm.min_timeout_sec}};
        if (deps.llm_temperature) llm_options.temperature = *deps.llm_temperature;
        if (deps.llm_max_tokens) llm_options.max_tokens = *deps.llm_max_tokens;
        llm_client =
            std::make_shared<infra::llm::LlamaClient>(std::move(transport), std::move(llm_options), 2, graph->telemetry,
                                                      graph->memory, [] { return std::chrono::system_clock::now(); });
    }
    if (deps.wrap_llm) llm_client = deps.wrap_llm(std::move(llm_client));
    graph->llm = llm_client;
    /* The system prompt the reply is built on, behind the holder the reload thread writes: one value, so a swap is
       what the next generation reads rather than a second copy nothing updates. */
    graph->prompt_source = std::make_shared<ConfigPromptSource>(config.llm.system_prompt);
    /* Hearing's client, only when an operator named a speech server — an empty endpoint is the documented feature off
       — and with a transport of its own, because the LLM client owns its handle and its worker threads. The same
       transport breakage as the reply's is a configuration fault, not a crash. */
    std::shared_ptr<core::media::ITranscriber> transcriber;
    if (!config.media.transcription.endpoint.empty()) {
        auto speech_transport = infra::http::make_curl_transport([] { return std::chrono::steady_clock::now(); });
        if (!speech_transport) {
            tel::Critical("app: libcurl could not be initialised for the transcriber");
            return std::unexpected(kExitConfig);
        }
        transcriber = std::make_shared<infra::speech::SpeechTranscriber>(
            std::move(speech_transport),
            infra::speech::SpeechTranscriberOptions{.endpoint = config.media.transcription.endpoint,
                                                    .model = config.media.transcription.model},
            graph->telemetry, [] { return std::chrono::steady_clock::now(); });
    }
    /* The handler's client is wrapped once, here: every generation it makes is one step of the turn's journal, and the
       raw client stays what the writer and the import use for their embeddings. Null writer means no wrap at all. */
    auto traced_llm = graph->trace_writer ? brain::trace_llm_client(llm_client, graph->trace_writer,
                                                                    [] { return std::chrono::steady_clock::now(); })
                                          : llm_client;
    /* Seeing's client, only while vision is on — the channel admits an image on the same flag, so a describer
       built with it off would never be asked. It talks to the reply server, the one llama.cpp instance that loads the
       model and its projector, so it adds a requester and no service; it has a transport of its own, like the
       transcriber's, because the LLM client owns its handle and its reply workers. The model is `media.vision_model`
       or, empty, the reply's own. */
    std::shared_ptr<core::media::IImageDescriber> describer;
    if (config.media.vision_enabled) {
        auto vision_transport = infra::http::make_curl_transport([] { return std::chrono::steady_clock::now(); });
        if (!vision_transport) {
            tel::Critical("app: libcurl could not be initialised for the describer");
            return std::unexpected(kExitConfig);
        }
        describer = std::make_shared<infra::llm::LlamaDescriber>(
            std::move(vision_transport),
            infra::llm::LlamaDescriberOptions{
                .endpoint = reply_endpoint,
                .model = config.media.vision_model.empty() ? reply_model : config.media.vision_model,
                /* No configured prompt: the adapter's own, which is part of the cache identity. */
                .prompt = {},
                .total_timeout = std::max(std::chrono::milliseconds{30'000},
                                          std::chrono::milliseconds{std::chrono::seconds{config.llm.min_timeout_sec}}),
                .description_max_chars = config.media.description_max_chars,
            },
            graph->telemetry, [] { return std::chrono::steady_clock::now(); });
    }
    /* The image generator, from the `image` section: the ComfyUI server, its workflow templates and the directory
       a finished picture is written to. It has a transport of its own for the same reason as the two above — each
       client owns its handle and its worker threads — and the same transport breakage is the same configuration
       fault. It is asked for a picture by `take_photo` alone. */
    auto image_transport = infra::http::make_curl_transport([] { return std::chrono::steady_clock::now(); });
    if (!image_transport) {
        tel::Critical("app: libcurl could not be initialised for the image generator");
        return std::unexpected(kExitConfig);
    }
    infra::comfy::ComfyClientOptions image_options;
    image_options.endpoint = config.image.endpoint.str();
    image_options.workflow_dir = config.image.workflow_dir;
    image_options.output_dir = config.image.output_dir;
    image_options.submit_timeout = std::chrono::milliseconds{std::chrono::seconds{config.image.submit_timeout_sec}};
    graph->image_generator = std::make_shared<infra::comfy::ComfyClient>(
        std::move(image_transport), std::move(image_options), graph->telemetry,
        [] { return std::chrono::steady_clock::now(); },
        [](std::chrono::milliseconds delay,
           aw::tpl::threading::CancellationToken token) -> aw::tpl::threading::tasks::Task<void> {
            co_return co_await aw::tpl::threading::tasks::async_sleep(delay, token);
        },
        infra::comfy::make_random_seed_fn());
    /* Speech's client, only while voice is on — `voice.enabled` false is the documented "no voice", so nothing is
       built that could be asked. It speaks Wyoming over TCP and owns a worker thread and no libcurl handle: a
       connection is made per request, to the `voice.endpoint` address, and the request is cut off by the section's
       text bound before one is opened. A note is kept in `voice.cache_dir` under what it is — the engine and the
       version the service names, the voice, the speed and the text — within the section's two bounds, when a
       directory is named at all. `record_audio` is its caller; the graph holds it for that tool. A synthesizer that
       came in through the seams takes the built one's place, whatever the section says. */
    if (deps.tts) {
        graph->tts = deps.tts;
    } else if (config.voice.enabled) {
        infra::speech::WyomingTtsOptions voice;
        voice.engine = config.voice.engine;
        voice.endpoint = config.voice.endpoint;
        voice.max_chars = config.voice.max_chars;
        voice.cache_dir = config.voice.cache_dir;
        voice.cache_max_entries = config.voice.cache_max_entries;
        voice.cache_max_bytes = config.voice.cache_max_bytes;
        graph->tts = std::make_shared<infra::speech::WyomingTtsClient>(
            infra::speech::tcp_connections(voice.connect_timeout), std::move(voice), graph->telemetry,
            [] { return std::chrono::steady_clock::now(); });
    }
    /* The web source, only while `web.enabled` is on — off is the documented "no web", so nothing is built that
       could fetch. A transport of its own, for the same reason as the three above. Every address it is asked for,
       and every hop of a redirect, is held to core's public-HTTPS rule; the section's feeds are the only addresses
       read as feeds; one fetch is bounded by the section's deadline and body cap, and a document by the contract's
       text cap. The poll built beside it is its caller. */
    if (config.web.enabled) {
        infra::web::WebSourceOptions web;
        web.feeds = config.web.feeds;
        web.timeout = std::chrono::seconds(config.web.fetch_timeout_sec);
        web.max_body_bytes = static_cast<std::size_t>(config.web.max_body_bytes);
        auto web_transport = infra::http::make_curl_transport([] { return std::chrono::steady_clock::now(); });
        if (!web_transport) {
            tel::Critical("app: libcurl could not be initialised for the web source");
            return std::unexpected(kExitConfig);
        }
        graph->web =
            std::make_shared<infra::web::WebContentSource>(std::move(web_transport), std::move(web), graph->telemetry,
                                                           [] { return std::chrono::steady_clock::now(); });
        /* Its poller, over the same feeds and the section's dedup window: the one caller of the source until a turn
           may name an address. One coroutine on the pool, cancelled and joined at shutdown like the retention job. The
           raw client goes in for the chunks' embeddings — not a generation of a turn, like the writer's. */
        graph->web_ingest = std::make_unique<WebIngest>(
            graph->web, graph->memory, llm_client, graph->bus, graph->telemetry, config.web.feeds,
            std::chrono::minutes{config.web.dedup_minutes}, [] { return std::chrono::system_clock::now(); },
            [](std::chrono::milliseconds delay, aw::tpl::threading::CancellationToken token) {
                return aw::tpl::threading::tasks::async_sleep(delay, token);
            },
            core::make_random_trace_id_fn());
    }
    /* The MCP client, only while `mcp.enabled`: off is the documented "no MCP" — no client is built, so no configured
       server is ever contacted and no MCP tool reaches the catalog. The tool executor below starts the refresh thread
       that lists every configured server, so a server that cannot be reached contributes nothing instead of failing
       the build; the shutdown stops the executor first, joining that thread, and then the client terminates its
       children. Only an HTTP server needs a libcurl transport; a stdio-only client holds none. */
    if (config.mcp.enabled) {
        infra::mcp::McpClientOptions mcp_options;
        mcp_options.enabled = true;
        for (const auto& setting : config.mcp.servers) {
            core::McpServerConfig server;
            server.name = setting.name;
            server.transport = setting.transport == "stdio" ? core::McpTransport::stdio : core::McpTransport::http;
            server.endpoint = setting.endpoint;
            server.command = setting.command;
            server.args = setting.args;
            server.env = setting.env;
            server.headers = setting.headers;
            server.connect_timeout = std::chrono::milliseconds{
                static_cast<std::chrono::milliseconds::rep>(setting.connect_timeout_sec) * 1000};
            server.call_timeout =
                std::chrono::milliseconds{static_cast<std::chrono::milliseconds::rep>(setting.call_timeout_sec) * 1000};
            mcp_options.servers.push_back(std::move(server));
        }
        std::shared_ptr<infra::http::IHttpTransport> mcp_transport;
        const bool needs_http = std::ranges::any_of(mcp_options.servers, [](const core::McpServerConfig& server) {
            return server.transport == core::McpTransport::http;
        });
        if (needs_http) {
            mcp_transport = infra::http::make_curl_transport([] { return std::chrono::steady_clock::now(); });
            if (!mcp_transport) {
                tel::Critical("app: libcurl could not be initialised for the MCP client");
                return std::unexpected(kExitConfig);
            }
        }
        graph->mcp =
            std::make_shared<infra::mcp::McpClient>(std::move(mcp_transport), std::move(mcp_options), graph->telemetry,
                                                    [] { return std::chrono::steady_clock::now(); });
    }
    /* The tool executor: the domain owns the registry, the validation and the execution, the root only hands it the
     * channel's read side, the bus, the store and the client, and the catalog is the tools that build ships. The raw
     * client goes in, not the traced wrapper: a note's embedding is not a generation of a turn, and neither is the
     * prompt a photo is engineered by. The picture family is the three clients above plus the character spec — the
     * specification the build embedded — and the husband's id, the identity `take_photo` authorises by; the speech
     * family is the synthesizer above, the section's text bound and the same id, the identity `record_audio`
     * authorises by. The describer is empty when vision is off and the synthesizer when voice is, and the tool is
     * then simply not registered. The MCP family gets the client above and the real steady clock; with `mcp.enabled`
     * off the client is null and no MCP provider is built. */
    graph->tools =
        tools::create_tool_executor(graph->telemetry, parts.queries, graph->bus, graph->memory, llm_client,
                                    {infra::character_spec::create_character_spec(), graph->image_generator, describer,
                                     config.telegram.husband_user_id},
                                    {graph->tts, config.voice.max_chars, config.telegram.husband_user_id},
                                    {graph->mcp, [] { return std::chrono::steady_clock::now(); }}, {parts.management});
    if (deps.wrap_tools) graph->tools = deps.wrap_tools(std::move(graph->tools));
    auto created = brain::create_orchestrator(
        graph->bus, graph->telemetry, std::move(traced_llm), graph->memory, graph->deferred, graph->tools,
        graph->prompt_source, config.telegram.husband_user_id, config.facts, config.brain, config.proactive,
        config.quiet_hours, config.presence, config.llm.tools,
        /* Hearing's two halves: the same read side the tools got, and the client
                                                 above — empty when the feature is off. */
        parts.queries, std::move(transcriber),
        /* Seeing's client, empty when vision is off; and the chat's `sendMessage` quota, which the pause behind every
           piece of a live reply is paced by. */
        std::move(describer), deps.orchestrator, rerank_enabled, graph->trace_writer, parts.confirmations,
        config.telegram.message_rate);
    graph->orchestrator = std::move(created.orchestrator);
    graph->proactive = std::move(created.proactive);
    /* The intake subscribes before anything publishes: the channel's messages and the engine's intents are translated
       into the turn request from the first one on, and the turn handler is subscribed by orchestrator->start() before
       the channel starts. */
    graph->turn_intake = std::make_unique<TurnIntake>(graph->bus);

    /* Persistence and retention are the root's: one bus consumer for both directions, and one coroutine that sleeps
       to local 03:00. Neither runs until the runtime starts the run. */
    graph->memory_writer = std::make_unique<MemoryWriter>(graph->bus, graph->memory, llm_client, graph->telemetry);
    /* The queue's due-time tick: the third producer of a turn behind the channel and the proactive engine, over the
       store the gate wrote. The run owns its coroutine and cancels it before Brain stops, so the turn its last pass
       publishes is served by the lane that is still running. */
    graph->deferred_scheduler = brain::create_deferred_turn_scheduler(
        graph->bus, graph->deferred, graph->memory, graph->telemetry, config.presence,
        [] { return std::chrono::system_clock::now(); }, core::make_random_trace_id_fn(),
        [](std::chrono::milliseconds delay, aw::tpl::threading::CancellationToken token) {
            return aw::tpl::threading::tasks::async_sleep(delay, token);
        });
    graph->retention = std::make_unique<RetentionJob>(
        graph->memory, config.storage.retention_days, config.storage.trace_retention_days,
        [telemetry = graph->telemetry, path = config.storage.path](core::Timestamp cutoff) {
            return infra::storage::prune_turn_traces(path, cutoff, *telemetry);
        },
        [] { return std::chrono::system_clock::now(); }, platform::local_calendar, platform::local_time_to_unix,
        [](std::chrono::milliseconds delay, aw::tpl::threading::CancellationToken token) {
            return aw::tpl::threading::tasks::async_sleep(delay, token);
        });
    /* The nightly backup of that same file, into `backups/` beside it: one VACUUM INTO through the storage module's own
       connection, verified before it is renamed into place. A copy that fails costs the night and nothing else. */
    graph->backup = std::make_unique<BackupJob>(
        std::filesystem::path{config.storage.path},
        [path = config.storage.path](const std::filesystem::path& destination) {
            return infra::storage::backup_database(path, destination.string());
        },
        available_space, [] { return std::chrono::system_clock::now(); }, platform::local_calendar,
        platform::local_time_to_unix,
        [](std::chrono::milliseconds delay, aw::tpl::threading::CancellationToken token) {
            return aw::tpl::threading::tasks::async_sleep(delay, token);
        });
    /* The same file's storage, sampled every minute: the bytes the database and WAL take, and the newest verified
       backup's write time. It opens nothing, so it is one more cancelled and joined coroutine, not a store. */
    graph->storage_metrics = std::make_unique<StorageMetricsJob>(
        std::filesystem::path{config.storage.path}, graph->telemetry,
        [](std::chrono::milliseconds delay, aw::tpl::threading::CancellationToken token) {
            return aw::tpl::threading::tasks::async_sleep(delay, token);
        });
    /* Every connection this build opens has migrated by now — the conversation store's and the queue's, each through
       open_database, and the journal's, which opens the same file they migrated. A database that could not be
       migrated never reached this line: the start failed with kExitFatal above, so readiness never reports it
       complete. */
    graph->telemetry->set_migrations_complete();
    return graph;
}

int import_history(const core::Config& config, const std::string& path, const RunOptions& options, const Graph& graph) {
    auto importer = options.history_importer;
    if (!importer) {
        /* The importer opens its own connection on storage.path, so a batch's transaction covers exactly this run's
           rows and cursor. A database that cannot be opened is a start-up failure, like the store's own. */
        auto opened = infra::storage::create_history_importer(config.storage.path, graph.telemetry);
        if (!opened) {
            tel::Critical("app: history import unavailable [{}]: {}", opened.error().code_name(),
                          opened.error().message);
            return kExitFatal;
        }
        importer = std::move(*opened);
    }
    /* The command is synchronous by design: nothing is subscribed until it returns, so the run's own thread is the
       one that waits for it, and the channel is reached only with the import finished. */
    core::RandomTraceIdSource trace_id;
    const auto started = std::chrono::steady_clock::now();
    const auto summary =
        importer->import(trace_id(), path, make_embed_hook(graph.memory, graph.llm, graph.telemetry)).result();
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    if (!summary) {
        tel::Error("app: history import failed source={} code={}: {}", path, summary.error().code_name(),
                   summary.error().message);
        return kExitFatal;
    }
    tel::Info("app: history import done source={} hash={} imported={} skipped={} quarantined={} batches={} "
              "already_applied={} elapsed_ms={}",
              summary->source, summary->file_hash, summary->imported, summary->skipped, summary->quarantined,
              summary->batches, summary->already_applied, elapsed.count());
    return kExitOk;
}

} // namespace aw::smlq_sfw::app::wiring
