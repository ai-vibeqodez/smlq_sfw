/** @file graph.hpp build_graph, RunState and Graph — the object graph one run owns, private to app/src/wiring/ */

#ifndef APP_SRC_WIRING_GRAPH_HPP
#define APP_SRC_WIRING_GRAPH_HPP

#include "app/runtime.hpp"
#include "brain/deferred.hpp"
#include "brain/orchestrator.hpp"
#include "brain/proactive.hpp"
#include "config_reload.hpp"
#include "wiring/backup.hpp"
#include "wiring/memory_writer.hpp"
#include "wiring/retention.hpp"
#include "wiring/storage_metrics.hpp"
#include "wiring/turn_intake.hpp"
#include "wiring/web_ingest.hpp"

#include "core/image/iimage_generator.hpp"
#include "core/llm/illm_client.hpp"
#include "core/media/imedia.hpp"
#include "core/storage/audit_store.hpp"
#include "core/storage/deferred_turn_store.hpp"
#include "core/storage/memory_store.hpp"
#include "core/tools/executor.hpp"
#include "core/web/iweb_content_source.hpp"
#include "core/trace/turn_trace.hpp"

#include <aw/tobus/subscription.hpp>

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace aw::smlq_sfw::infra::mcp {
class McpClient;
} // namespace aw::smlq_sfw::infra::mcp

namespace aw::smlq_sfw::app::wiring {

/* What the asynchronous callbacks report. They run on pool threads, and neither the composition root's frame nor its
   stack may be read from there once the run is under way, so the state is heap-owned and both capture a shared_ptr to
   it. stop_source itself is the host's, which must outlive the call (runtime.hpp). */
struct RunState {
    explicit RunState(StopSource& source)
        : stop_source(&source) {}

    std::atomic<int> exit_code{0};
    std::atomic<bool> start_failed{false};
    StopSource* stop_source;
};

/* The collaborators one run owns, in the order the shutdown disposes of them: the web poll, the deferred tick, the
   proactive tick and the turn intake are cancelled before the orchestrator stops, the orchestrator stops before the
   tool executor stops — joining its MCP refresh thread and ending its photo jobs — the MCP client's children are
   terminated next, the writer's subscriptions, the two nightly jobs and the storage sampler are finished before the
   final drain, the
   channel stops last, and the root's channel-error subscription is cancelled after the final drain. */
struct Graph {
    std::shared_ptr<core::ITelemetry> telemetry;
    std::shared_ptr<aw::tobus::IEventBus> bus;
    std::shared_ptr<core::IMemoryStore> memory;
    /* The sleep gate's queue: the reply pipeline writes it and the tick below reads it, so the run holds one of each
       over the one database file. */
    std::shared_ptr<core::IDeferredTurnStore> deferred;
    /* The management audit and its pending confirmations: the channel's owner-command half and the tools factory
       share it, and the pipeline's checkpoint reads the same pending row. */
    std::shared_ptr<core::IAuditStore> audit;
    /* `llm.system_prompt` behind the app's reloadable holder: Brain's handler reads it on every generation and the
       reload thread replaces it, so a validated swap reaches the next reply. */
    std::shared_ptr<ConfigPromptSource> prompt_source;
    /* The one model client of the run: Brain's handler, the writer and the import's embedding hook share it. */
    std::shared_ptr<core::llm::ILLMClient> llm;
    /* The tool executor Brain's turn calls go through: `domains/tools` behind the `core` query, so the root links no
       provider and Brain links the domain not at all. A call is one coroutine on the lane that is already joined — a
       synthesis included, which waits for its note inside the call's deadline; a synthesis that outlives that deadline
       is the executor's `tool_timeout`, and its provider, resuming after the lane stopped, reads its own token and
       drops the note. A photo job a `take_photo` call left behind is not joined by the lane, and the root calls the
       executor's `stop()` once the lane has stopped. */
    std::shared_ptr<core::IToolExecutor> tools;
    /* The MCP client the `mcp` section configures, behind `core`'s query so the root links no transport and Brain no
       server. The tool executor's refresh thread lists each server in the background; the shutdown terminates every
       child after that thread is joined. Null while `mcp.enabled` is false — no client is built and no MCP tool is
       listed. */
    std::shared_ptr<infra::mcp::McpClient> mcp;
    /* The ComfyUI client the `image` section configures: the generator a picture request asks for, behind `core`'s
       query so the root links no workflow and Brain links no file. Built with the graph because the section is read
       by a feature; it has no shutdown step of its own — its one worker thread finishes the call it was given, and
       a job still in flight is given up at ComfyUI on the way out. */
    std::shared_ptr<core::image::IImageGenerator> image_generator;
    /* Speech's client: the Wyoming Piper service the `voice` section names, built while `voice.enabled` is on — or
       the synthesizer a host brought through `GraphDeps::tts`, which takes its place whatever the section says —
       behind `core`'s synthesizer query so the root links the adapter and `record_audio` links neither. It
       has no shutdown step of its own — its one worker thread finishes the request it was given, and a read that has
       not been answered is cut within one slice of a cancellation; a synthesis a cancelled call left waiting ends at
       its next frame, and the coroutine that awaits it, resumed on the pool once the worker answered, reads its own
       token first — never a member of a client the shutdown may already have destroyed. Empty, and the catalog has
       no `record_audio`. */
    std::shared_ptr<core::media::ITTSClient> tts;
    /* The web source, built only while `web.enabled` is on: the allowlisted fetcher behind `core`'s query, reading
       the `web` section's feeds, deadline and body cap. Empty, and nothing is ever fetched from the web. */
    std::shared_ptr<core::web::IWebContentSource> web;
    /* Its poller, built with the source and only with it: the root's third publisher — one `WebContentEvent` per
       document the store kept — so the run owns its coroutine and cancels it before Brain stops. */
    std::unique_ptr<WebIngest> web_ingest;
    std::unique_ptr<core::channel::IChannel> channel;
    std::unique_ptr<brain::Orchestrator> orchestrator;
    /* The engine that writes first: it publishes one intent and subscribes to nothing, so it is not one of the
       orchestrator's handlers — the run owns its tick coroutine and cancels it at shutdown. */
    std::unique_ptr<brain::IProactiveEngine> proactive;
    /* The queue's due-time tick: the same kind of producer, publishing the turns the sleep gate stored. The run owns its
       coroutine and cancels it before Brain stops, so a turn it published on the way out is served. */
    std::unique_ptr<brain::IDeferredTurnScheduler> deferred_scheduler;
    /* What turns MessageReceivedEvent and ProactiveIntentEvent into the one TurnRequestEvent: the graph's own
       subscription, cancelled by the root before the bus is drained. */
    std::unique_ptr<TurnIntake> turn_intake;
    std::unique_ptr<MemoryWriter> memory_writer;
    /* The nightly cleanup, the nightly backup of the file that cleanup edits and the minute-by-minute storage sampler:
       the first two sleep to their own local hour on the host's calendar, the last reports the database's bytes and the
       newest backup's age; all three are cancelled and joined at shutdown. */
    std::unique_ptr<RetentionJob> retention;
    std::unique_ptr<BackupJob> backup;
    std::unique_ptr<StorageMetricsJob> storage_metrics;
    /* The debug journal's writer, when it could be opened; null means the run is simply untraced. Declared after the
       orchestrator so the brain stops before the queue is drained, and stopped explicitly in runtime.cpp. */
    std::shared_ptr<core::ITurnTraceWriter> trace_writer;
    std::optional<aw::tobus::Subscription> channel_errors;
};

/* The seams a non-bot host such as the eval command pins without changing the product graph: a client of its own,
   the temperature and output reserve for that run's real client, the wrappers around the client and the tool
   executor, the journal writer, the synthesizer and the turn's pacing. Every empty field is the production choice, so
   the bot calls build_graph with the default and sees the same graph it always did. */
struct GraphDeps {
    std::shared_ptr<core::llm::ILLMClient> llm;
    std::optional<double> llm_temperature;
    std::optional<std::int32_t> llm_max_tokens;
    std::function<std::shared_ptr<core::llm::ILLMClient>(std::shared_ptr<core::llm::ILLMClient>)> wrap_llm;
    std::function<std::shared_ptr<core::IToolExecutor>(std::shared_ptr<core::IToolExecutor>)> wrap_tools;
    std::shared_ptr<core::ITurnTraceWriter> trace_writer;
    /* The synthesizer in place of the one the `voice` section builds — a scripted one, so a test can hold a
       `record_audio` call for as long as it needs. The section's text bound still applies to it. */
    std::shared_ptr<core::media::ITTSClient> tts;
    brain::OrchestratorDeps orchestrator;
};

/* Builds the whole graph — telemetry, the bus, the conversation store, the deferred queue, the writer, the retention
   and backup jobs, the channel, the root's channel-error reaction, the LLM client, the image generator and the
   orchestrator — without starting anything. Returns the
   exit code on failure: kExitConfig when the metrics endpoint cannot be bound or libcurl cannot start, kExitFatal
   when the channel factory returns nothing or the database cannot be opened or migrated. */
[[nodiscard]] std::expected<std::unique_ptr<Graph>, int> build_graph(const core::Config& config,
                                                                     ChannelFactory channel_factory,
                                                                     const std::shared_ptr<RunState>& state,
                                                                     const GraphDeps& deps = {});

/* Runs `--import-history`'s one command over the built graph: the export's rows land in the store, each followed by
   its embedding through the writer's own routine, and the outcome is one summary record (source, hash, counts,
   elapsed) or one `Error` naming the code — never a message's text. A rerun of an export the store already holds
   writes nothing. Returns `kExitOk`, or `kExitFatal` when the import could not run or refused the file. */
[[nodiscard]] int import_history(const core::Config& config, const std::string& path, const RunOptions& options,
                                 const Graph& graph);

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_GRAPH_HPP
