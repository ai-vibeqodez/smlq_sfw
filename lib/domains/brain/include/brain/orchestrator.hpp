/** @file orchestrator.hpp Orchestrator: owns the handlers and one ordered stop(); create_orchestrator */

#ifndef BRAIN_ORCHESTRATOR_HPP
#define BRAIN_ORCHESTRATOR_HPP

#include "brain/activity.hpp"
#include "brain/echo_delay.hpp"
#include "brain/handler.hpp"
#include "brain/proactive.hpp"
#include "brain/prompt_source.hpp"
#include "core/config/brain.hpp"
#include "core/config/facts.hpp"
#include "core/config/llm.hpp"
#include "core/config/presence.hpp"
#include "core/config/proactive.hpp"
#include "core/config/quiet_hours.hpp"
#include "core/config/telegram.hpp"
#include "core/channel/management.hpp"
#include "core/channel/queries.hpp"
#include "core/events/channel.hpp"
#include "core/llm/illm_client.hpp"
#include "core/media/imedia.hpp"
#include "core/storage/deferred_turn_store.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"
#include "core/trace/turn_trace.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/event_bus.hpp>
#include <aw/tobus/subscription.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace aw::smlq_sfw::brain {

/*
 * Orchestrator owns the handlers and their shared lifetime: one cancellation source and one task group for all of
 * them, so stop() is a single, ordered shutdown. It subscribes to nothing itself and holds no business rule —
 * a turn's stages are `TurnPipeline`, and the one handler that feeds it is `TurnHandler`; neither is a method here.
 * Handlers are injected; the composition root (create_orchestrator) decides which ones make up the product.
 */
class Orchestrator {
public:
    /* `bus` is forwarded to each handler's runner, which is the one component that subscribes; `telemetry` is what
       the runners report their lane through. `handlers` may be empty for a test that wants the lifetime only. */
    Orchestrator(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry);
    ~Orchestrator();
    Orchestrator(const Orchestrator&) = delete;
    Orchestrator& operator=(const Orchestrator&) = delete;

    /* Adds a handler before start(). The orchestrator takes ownership and binds it to the shared lifetime. The
        handler's work goes through one lane, batched by `batch_key`, ordered by `priority` between batches and bounded
        by `limits`. */
    template <class T>
    void add_handler(std::unique_ptr<Handler<T>> handler, HandlerLimits limits = {},
                     std::function<bool(const T&)> priority = {}, std::function<BatchKey(const T&)> batch_key = {});

    /* Subscribes every handler. Idempotent while running. After stop() it is refused with an Error and nothing is
        resubscribed: a stopped orchestrator is terminal, and the root builds a new one for a new run (a handler's
        cancellation token is spent, so a restart would accept deliveries only to drop them). */
    void start();
    /* The shutdown order, which the composition root's sequence made load-bearing and test_orchestrator pins:
       unsubscribe all handlers, let deliveries in flight finish, cancel what they spawned, join it, then drain once
       more so commands published just before cancellation are delivered while their consumers still exist.
       Idempotent, and terminal: the stop is cleared only once the whole sequence ran, so a throw inside it cannot
       leave the destructor thinking the shutdown already happened. The root still drains again after this: the
       quiescence point is its decision, not Brain's. */
    void stop();

private:
    void add_runner(std::unique_ptr<HandlerBase> runner);

    std::shared_ptr<aw::tobus::IEventBus> bus_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::vector<std::unique_ptr<HandlerBase>> runners_;
    /* Declared after bus_ and runners_, so destroyed before them: every coroutine is joined by stop() first. */
    aw::tpl::threading::CancellationTokenSource cancel_;
    aw::tpl::threading::tasks::TaskGroup tasks_;
    bool started_{false};
    /* Once stop() ran the token is cancelled and the group is joined: there is nothing left to start. */
    bool stopped_{false};
};

/* `limits` bound the handler's work, `batch_key` decides what one batch is and `priority` decides between the waiting
 *  ones (HandlerLimits, BatchKey); the defaults are the production bound, one batch per chat and no priority. */
template <class T>
void Orchestrator::add_handler(std::unique_ptr<Handler<T>> handler, HandlerLimits limits,
                               std::function<bool(const T&)> priority, std::function<BatchKey(const T&)> batch_key) {
    add_runner(std::make_unique<HandlerRunner<T>>(bus_, std::move(handler), cancel_, tasks_, telemetry_, limits,
                                                  std::move(priority), std::move(batch_key)));
}

/* What the factory hands the composition root: the set of handlers and, beside it, the engine that writes first.
   The engine is not a handler — it subscribes to nothing — so it cannot ride the orchestrator's own task group, and
   the run owns its tick coroutine and cancels it at shutdown. */
struct BrainAssembly {
    std::unique_ptr<Orchestrator> orchestrator;
    std::unique_ptr<IProactiveEngine> proactive;
};

/* The production assembly's time and pacing, injectable for an e2e graph: every field empty means the production
   object — NaturalEchoDelay, async_sleep, the two real clocks and the host's calendar — so the app passes no deps and
   a test passes only what the case pins. `next_quiet_end` empty is the production derivation from `quiet_hours` and
   the same calendar. */
struct OrchestratorDeps {
    std::shared_ptr<EchoDelayPolicy> echo_delay;
    sleep_fn sleep;
    steady_clock_fn steady_clock;
    wall_clock_fn wall_clock;
    local_calendar_fn calendar;
    local_to_unix_fn to_unix;
    next_quiet_end_fn next_quiet_end;
};

/** Creates the production Orchestrator with its production handler set — the one turn handler, over the one turn
 *  pipeline, for every trigger — wired with NaturalEchoDelay, async_sleep, the two real clocks and the budgeted prompt
 *  builder, the set only this domain knows, plus the proactive engine over its one policy. The composition root calls
 *  it and never names a handler, a policy, a sleeper or a builder. Tests build the Orchestrator themselves and add
 *  handlers with fakes.
 *  `prompt_source` is the persona the reply is built on — `llm.system_prompt` behind the app's reloadable holder, which
 *  the composition root passes through untouched and the pipeline reads per generation. `husband_user_id` is the one
 *  sender whose waiting batch leaves before any other's (0 = nobody), and the chat the proactive engine writes first
 *  to, the husband's private chat being his user id; it is a value the root reads from config, not a collaborator.
 *  `facts` are the extraction's two switches the reply's tail reads; `brain` is the reply's own switch — whether it
 *  goes out with the character's typos — and the generator it needs is built here and nowhere else; `proactive`,
 *  `quiet_hours` and `presence` are the bounds of writing first and the window the derived activity state reads,
 *  whose one engine, policy and tick are built here. `memory` is read-only as a
 *  conversation store here — the app's MemoryWriter is what stores the turns — and the fact store is the one thing the
 *  pipeline writes itself, because only the pipeline knows what the extraction accepted. `deferred` is the sleep gate's
 *  queue: the pipeline stores a message it cannot answer tonight, and the app's own tick resumes it from this same
 *  store. `tools` is the executor a turn's tool calls go through — the app's `domains/tools` behind `core`'s query, so
 *  this factory names no registry, provider or MCP type — and the pipeline holds it for the loop that calls it. `llm_tools`
 *  is that loop's one bound, `llm.tools.max_rounds`, and the app passes the llm section's own value.
 *  `channel_queries` and `transcriber` are hearing's two halves: the channel's read side is what a voice note's bytes
 *  are downloaded through, and the speech client turns them into words. Both absent is the feature off — a channel with
 *  no transcriber configured drops the note before the bus, so a turn never meets one (RULE-CHAT-13). `describer` is
 *  seeing's client: the same channel read side downloads the image, and this turns it into a description. Absent is
 *  vision off — a channel with `media.vision_enabled` off drops the image before the bus, so a turn never meets one
 *  (RULE-CHAT-14).
 *  `message_rate` is the chat's `sendMessage` quota, `telegram.message_rate`: one refill period of it is the floor the
 *  pause behind every piece of a live reply is moved up to, so no piece is offered before the bucket gave back the
 *  token the last one spent. Unset, or a rate that never refills, floors nothing. */
[[nodiscard]] BrainAssembly
create_orchestrator(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry,
                    std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::IMemoryStore> memory,
                    std::shared_ptr<core::IDeferredTurnStore> deferred, std::shared_ptr<core::IToolExecutor> tools,
                    std::shared_ptr<IPromptSource> prompt_source, core::UserId husband_user_id, core::FactsConfig facts,
                    core::BrainConfig brain, core::ProactiveConfig proactive, core::QuietHoursConfig quiet_hours,
                    core::PresenceConfig presence, core::LlmToolsConfig llm_tools,
                    std::shared_ptr<core::channel::IChannelQueries> channel_queries = {},
                    std::shared_ptr<core::media::ITranscriber> transcriber = {},
                    std::shared_ptr<core::media::IImageDescriber> describer = {}, const OrchestratorDeps& deps = {},
                    bool rerank_enabled = false, std::shared_ptr<core::ITurnTraceWriter> trace_writer = {},
                    std::shared_ptr<core::IConfirmationCheckpoint> confirmations = {},
                    std::optional<core::RateLimit> message_rate = std::nullopt);

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_ORCHESTRATOR_HPP
