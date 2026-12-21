/** @file runtime.cpp The runtime's lifecycle: configure the log, build the graph, start the channel, wait for a stop
    and shut down in order. The graph itself is app/src/wiring/; app.cpp's run() is the CLI bootstrap around this. */

#include "app/runtime.hpp"

#include "config_reload.hpp"
#include "mcp/mcp_client.hpp"
#include "platform/signal.hpp"
#include "telemetry/logger.hpp"
#include "wiring/graph.hpp"
#include "wiring/logging.hpp"
#include "wiring/signals.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>

#include <chrono>
#include <exception>
#include <memory>
#include <thread>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app {

int run_configured(const core::Config& config, ChannelFactory channel_factory, StopSource& stop_source,
                   const RunOptions& options) {
    if (const int configured = wiring::configure_logging(config); configured != kExitOk) return configured;

    auto state = std::make_shared<wiring::RunState>(stop_source);
    /* A host that brought its own model client or synthesizer sees them in the graph in place of the built ones. */
    wiring::GraphDeps deps;
    deps.llm = options.llm;
    deps.tts = options.tts;
    auto built = wiring::build_graph(config, std::move(channel_factory), state, deps);
    if (!built) return built.error();
    const std::unique_ptr<wiring::Graph> graph = std::move(*built);

    /* The reload thread comes after the graph, because what it writes is the graph's prompt source; a run whose host
       named no file has no watcher, and every setting is restart-only. Its baseline is the configuration this run was
       built from, so a replacement is diffed against what is actually running. */
    std::unique_ptr<ConfigReloader> reloader;
    if (options.config_path.empty()) {
        tel::Info("app: no config path — every setting is restart-only");
    } else {
        reloader =
            std::make_unique<ConfigReloader>(options.config_path, graph->prompt_source, graph->telemetry, config);
        reloader->start();
    }

    /* --import-history is a command before the bot exists: the operator reads what landed, and a failed import ends
       the run here — nothing is subscribed, nothing has started, and the channel is never reached. */
    if (options.import_history) {
        if (const int imported = wiring::import_history(config, *options.import_history, options, *graph);
            imported != kExitOk)
            return imported;
    }

    /* The writer subscribes before the channel starts, so the first accepted message is already remembered. */
    graph->memory_writer->start();
    /* Brain subscribes before the channel starts too: a message the channel accepts must already have a handler. */
    graph->orchestrator->start();

    /* The nightly cleanup: one coroutine on the pool, cancelled and joined at shutdown like every other task. */
    aw::tpl::threading::CancellationTokenSource retention_cancel;
    aw::tpl::threading::tasks::TaskGroup retention_tasks;
    aw::tpl::threading::tasks::co_spawn(retention_tasks, graph->retention->run(retention_cancel.token()),
                                        [](std::exception_ptr ep) {
                                            if (ep) tel::Error("app: retention failed: {}", wiring::describe(ep));
                                        });

    /* The nightly backup, the same shape: it sleeps to local 02:00 and, awake, copies and rotates. Nothing it does
       publishes an event, so its cancellation is the ordinary end of the run's background work, and a copy that is
       already under way is waited for rather than cut. */
    aw::tpl::threading::CancellationTokenSource backup_cancel;
    aw::tpl::threading::tasks::TaskGroup backup_tasks;
    aw::tpl::threading::tasks::co_spawn(backup_tasks, graph->backup->run(backup_cancel.token()),
                                        [](std::exception_ptr ep) {
                                            if (ep) tel::Error("app: backup failed: {}", wiring::describe(ep));
                                        });

    /* The storage sampler: database bytes and the last verified backup's age for the SLO dashboard. It reports once
       at start, then every minute; it opens no store and publishes nothing, so its cancellation is the ordinary end of
       a background observer. */
    aw::tpl::threading::CancellationTokenSource storage_cancel;
    aw::tpl::threading::tasks::TaskGroup storage_tasks;
    aw::tpl::threading::tasks::co_spawn(storage_tasks, graph->storage_metrics->run(storage_cancel.token()),
                                        [](std::exception_ptr ep) {
                                            if (ep) tel::Error("app: storage metrics failed: {}", wiring::describe(ep));
                                        });

    /* The queue's due-time tick: one coroutine that reads the rows the sleep gate stored and publishes the turns that
       answer them. It runs after Brain's handler is subscribed, and the shutdown cancels it before Brain stops, so the
       turn a last pass published is still served. */
    aw::tpl::threading::CancellationTokenSource deferred_cancel;
    aw::tpl::threading::tasks::TaskGroup deferred_tasks;
    aw::tpl::threading::tasks::co_spawn(deferred_tasks, graph->deferred_scheduler->run(deferred_cancel.token()),
                                        [](std::exception_ptr ep) {
                                            if (ep) tel::Error("app: deferred tick failed: {}", wiring::describe(ep));
                                        });

    /* The engine that writes first: it is asleep for a minute at a time and owns no thread, so it is one more tracked
       coroutine. Its intent is a bus event, which is why the cancel below has to come before Brain stops. */
    aw::tpl::threading::CancellationTokenSource proactive_cancel;
    aw::tpl::threading::tasks::TaskGroup proactive_tasks;
    aw::tpl::threading::tasks::co_spawn(proactive_tasks, graph->proactive->run(proactive_cancel.token()),
                                        [](std::exception_ptr ep) {
                                            if (ep) tel::Error("app: proactive tick failed: {}", wiring::describe(ep));
                                        });

    /* The web poll, only while the run built one: its first pass is one interval in, and a pass that is storing when
       the cancellation lands finishes the fetch it is in under the source's deadline. It publishes `WebContentEvent`,
       so its cancellation below comes before Brain stops, like the two ticks above. */
    aw::tpl::threading::CancellationTokenSource web_cancel;
    aw::tpl::threading::tasks::TaskGroup web_tasks;
    if (graph->web_ingest) {
        aw::tpl::threading::tasks::co_spawn(web_tasks, graph->web_ingest->run(web_cancel.token()),
                                            [](std::exception_ptr ep) {
                                                if (ep) tel::Error("app: web poll failed: {}", wiring::describe(ep));
                                            });
    }

    /* The start guard is a detached task on a pool thread, so it is tracked: the run waits for it below, and its
       error handler captures the run state rather than this frame. */
    aw::tpl::threading::tasks::TaskGroup start_guard;
    aw::tpl::threading::tasks::co_spawn(start_guard, graph->channel->start(), [state](std::exception_ptr ep) {
        if (!ep) return;
        state->start_failed.store(true, std::memory_order_release);
        state->exit_code.store(kExitFatal, std::memory_order_release);
        state->stop_source->request_stop();
        tel::Critical("app: channel start failed: {}", wiring::describe(ep));
    });

    tel::Info("app: running — Ctrl+C to stop");
    while (!stop_source.stop_requested() && !state->start_failed.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    /* A signal ends the loop: put the default disposition back first, so a second Ctrl+C during the shutdown
     * below terminates the process instead of waiting for a handler that has already done its job. */
    if (stop_source.signal_number() != 0) {
        platform::reset_signal_handlers_to_default();
        tel::Info("app: signal {} received, initiating shutdown", stop_source.signal_number());
    }
    tel::Info("app: shutdown initiated");
    /* The order is the point, and each step depends on the one before: the channel stops adding to the bus, and
       Initiative — the one producer that writes without being asked — is refused with it, its tick joined before any
       other phase's work, so a shutdown never opens with a new proactive message. The deferred tick, the root's
       publisher of resumed turns, then stops its last pass joined, so the turn it published on the way out is served
       before the lane stops; the web poll — the third producer, of stored documents — with it, so Brain can stop
       without a later event going unhandled; the intake then stops translating, so no request is published after its
       handler's subscriptions are gone; Brain's stop() joins its handler and delivers what it published on the way
       out; the tool executor's stop then joins the MCP refresh thread and ends the photo jobs its turns left behind,
       the last publisher of a photo command; the MCP client then terminates and reaps its stdio children, so nothing
       it started outlives the lane that could call it; the drain is the root's own quiescence point, so no command
       delivery is in flight when the channel tears down. The channel's stop() then settles pending sends, closes
       TDLib and destroys the client, each bounded and logged. */
    graph->channel->stop_accepting();
    proactive_cancel.cancel();
    proactive_tasks.wait();
    deferred_cancel.cancel();
    deferred_tasks.wait();
    web_cancel.cancel();
    web_tasks.wait();
    graph->turn_intake->stop();
    graph->orchestrator->stop();
    /* The tool executor ends first: its stop joins the MCP refresh thread, so no list is in flight when the MCP
       client stops next, and it cancels and joins every photo job a turn left running — the generator gives a
       submitted job up at ComfyUI on its way out — so a picture it had just finished is published while the channel
       still delivers. The turn lane is joined in both, so every executor call is over; a provider's coroutine may
       outlive its call, and `record_audio`'s, resuming after a late synthesis, drops the note by reading its token
       before it touches anything of the graph. */
    graph->tools->stop();
    /* The MCP client's children end here: the refresh thread is joined, so nothing lists a server while the client
       terminates and reaps every stdio child, before the bus drains. */
    if (graph->mcp) graph->mcp->stop();
    /* The brain's lane is joined, so every generation has already enqueued its step: draining here writes them before
       the process (and the logger) goes away. A null writer is an untraced run. */
    if (graph->trace_writer) graph->trace_writer->stop();
    /* Nothing reads the prompt once Brain stopped, and the channel can no longer publish: the watcher is joined
       here, before the drain, so no reload writes the source while the teardown runs. */
    if (reloader) reloader->stop();
    stop_source.brain_stopped();
    graph->bus->drain().wait();
    tel::Info("app: bus drained");
    graph->channel->stop().wait();
    /* The writer's subscriptions go before the final drain, so every delivery they spawned is finished by the time
       the run returns; the two nightly jobs are asleep for hours and are cancelled, not waited out — a copy or a delete
       that has already started finishes, which is why those are the two steps here that can take a moment. The storage
       sampler is cancelled with them; its last sample is a stat, so it is joined without a wait. */
    graph->memory_writer->stop();
    retention_cancel.cancel();
    retention_tasks.wait();
    backup_cancel.cancel();
    backup_tasks.wait();
    storage_cancel.cancel();
    storage_tasks.wait();
    /* A start() that was still in flight may only now fail, and its handler writes the run state: waiting for the
       guard is what keeps it off a frame that is going away. It is normally finished long before. */
    start_guard.wait();
    /* No publisher is left at this point — Brain joined its handlers and the receive thread is joined — so this is
       the root's last word: every delivery spawned during the teardown has run, including a terminal event that beat
       the channel's close. Only then is the subscription dropped and the frame free to die. */
    graph->bus->drain().wait();
    if (graph->channel_errors.has_value()) graph->channel_errors->cancel();
    tel::Info("app: shutdown complete");
    return state->exit_code.load(std::memory_order_acquire);
}

int run_with_signals(const core::Config& config, ChannelFactory channel_factory, const RunOptions& options) {
    int code = kExitFatal;
    try {
        /* Declared before the handler guard so it dies after it: the slot is cleared before the source is gone and
           the handlers are already back to default, so a signal never reaches a dead object. */
        wiring::SignalStopSource stop_source;
        /* The guard restores the previous handlers on every exit path, including the exceptions caught below. */
        const platform::ScopedSignalHandlers signal_handlers{wiring::on_signal};
        code = run_configured(config, std::move(channel_factory), stop_source, options);
    } catch (const std::exception& e) {
        tel::Critical("app: fatal error: {}", e.what());
    } catch (...) {
        tel::Critical("app: fatal error: non-std exception");
    }
    return code;
}

} // namespace aw::smlq_sfw::app
