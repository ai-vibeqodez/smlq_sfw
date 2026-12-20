/** @file orchestrator.cpp the registry: start()/stop() over the runner set; the production factory (the one turn
    pipeline, the one turn handler, the two engines it reads and the proactive engine) */

#include "brain/orchestrator.hpp"

#include "brain/activity.hpp"
#include "brain/attitude.hpp"
#include "brain/mood.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "character/proactive_engine.hpp"
#include "character/reply_style.hpp"
#include "handlers/turn_handler.hpp"
#include "platform/local_time.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "prompt/untrusted_text.hpp"
#include "tools/tool_index.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/async_sleep.hpp>
#include <aw/tobus/event_bus.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

namespace {

/* The production draw: values in [0, kTypoDrawRange) from one generator the whole handler shares. The mutex is what
   makes that safe on the pool's threads, since std::mt19937_64 is not thread-safe and a lane may move between them;
   the modulo of a 64-bit draw is uniform enough for a 2 % rate. */
typo_draw_fn make_typo_draw() {
    auto seed = std::make_shared<std::mt19937_64>(std::random_device{}());
    auto mutex = std::make_shared<std::mutex>();
    return [seed = std::move(seed), mutex = std::move(mutex)]() -> std::uint32_t {
        std::scoped_lock lock(*mutex);
        return static_cast<std::uint32_t>((*seed)() % kTypoDrawRange);
    };
}

/* One refill period of a token bucket, to the millisecond: how long the bucket takes to give back the token a
   message spends. A rate unset, or one that never refills, has no period and answers zero. */
[[nodiscard]] std::chrono::milliseconds refill_period(const std::optional<core::RateLimit>& rate) {
    if (!rate || rate->refill_per_sec <= 0.0) return {};
    return std::chrono::round<std::chrono::milliseconds>(std::chrono::duration<double>{1.0 / rate->refill_per_sec});
}

} // namespace

Orchestrator::Orchestrator(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry)
    : bus_(std::move(bus)),
      telemetry_(std::move(telemetry)) {}

Orchestrator::~Orchestrator() {
    stop();
}

void Orchestrator::add_runner(std::unique_ptr<HandlerBase> runner) {
    /* A running orchestrator would leave the new handler unsubscribed until the next start(), and a stopped one has
       no start() left: wire the set before starting it, and never after stopping it. */
    if (started_ || stopped_) {
        tel::Error("brain: add_handler after start() or stop() is ignored — handlers are wired before start()");
        return;
    }
    runners_.push_back(std::move(runner));
}

void Orchestrator::start() {
    if (stopped_) {
        tel::Error("brain: start() refused — a stopped orchestrator is terminal, build a new one");
        return;
    }
    if (started_) return;
    started_ = true;
    tel::Info("brain: starting orchestrator handlers={}", runners_.size());
    for (auto& runner : runners_)
        runner->start();
    tel::Info("brain: orchestrator started");
}

void Orchestrator::stop() {
    if (!started_) return;
    tel::Info("brain: stopping orchestrator");
    /* Every runner stops in the same order — unsubscribe, drain, cancel, join — so by the time the last one
       returns, every delivery has been served or declined and every spawned task has finished. One final drain:
       a handler may have published a command on its way out (an echo whose timer fired just before cancel), and
       that command must reach its consumer while the consumer still exists. */
    for (auto& runner : runners_)
        runner->stop();
    bus_->drain().wait();
    /* Cleared last, never first: a stop that fails part-way leaving `started_` true is retried by the destructor,
       whereas clearing it first would make the destructor skip the join and drop the group under a live lane. */
    started_ = false;
    stopped_ = true;
    tel::Info("brain: orchestrator stopped");
}

BrainAssembly create_orchestrator(
    std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry,
    std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::IMemoryStore> memory,
    std::shared_ptr<core::IDeferredTurnStore> deferred, std::shared_ptr<core::IToolExecutor> tools,
    std::shared_ptr<IPromptSource> prompt_source, core::UserId husband_user_id, core::FactsConfig facts,
    core::BrainConfig brain, core::ProactiveConfig proactive, core::QuietHoursConfig quiet_hours,
    core::PresenceConfig presence, core::LlmToolsConfig llm_tools,
    std::shared_ptr<core::channel::IChannelQueries> channel_queries,
    std::shared_ptr<core::media::ITranscriber> transcriber, std::shared_ptr<core::media::IImageDescriber> describer,
    const OrchestratorDeps& deps, bool rerank_enabled, std::shared_ptr<core::ITurnTraceWriter> trace_writer,
    std::shared_ptr<core::IConfirmationCheckpoint> confirmations, std::optional<core::RateLimit> message_rate) {
    /* The production set, and the only place that knows the turn's policy, sleeper, prompt shape and randomness:
       NaturalEchoDelay, the real async_sleep, the two real clocks, the budgeted builder, the profile reader and the
       mood engine over the same store, and the typo pass with its one generator. Every default here is the production
       object; a test passes only the one element its case pins. The pipeline is built once and injected, so a later
       trigger's handler runs the same stages. The husband is the one sender whose waiting batch leaves first; an
       unset id (0) matches no sender, so nobody has priority. */
    const auto sleep =
        deps.sleep ? deps.sleep : sleep_fn{[](std::chrono::milliseconds d, aw::tpl::threading::CancellationToken t) {
            return aw::tpl::threading::tasks::async_sleep(d, t);
        }};
    const auto steady =
        deps.steady_clock ? deps.steady_clock : steady_clock_fn{[] { return std::chrono::steady_clock::now(); }};
    const auto wall =
        deps.wall_clock ? deps.wall_clock : wall_clock_fn{[] { return std::chrono::system_clock::now(); }};
    const auto calendar = deps.calendar ? deps.calendar : local_calendar_fn{platform::local_calendar};
    const auto to_unix = deps.to_unix ? deps.to_unix : local_to_unix_fn{platform::local_time_to_unix};
    next_quiet_end_fn next;
    if (deps.next_quiet_end) {
        next = deps.next_quiet_end;
    } else {
        next = [quiet_hours, calendar, to_unix](std::chrono::system_clock::time_point now) {
            return next_quiet_end(quiet_hours, now, calendar, to_unix);
        };
    }
    const auto delay = deps.echo_delay ? deps.echo_delay : std::make_shared<NaturalEchoDelay>();
    // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks) — a std::function copy the analyzer mistakes for a leak
    const auto mood_now =
        timestamp_fn{[wall] { return std::chrono::time_point_cast<core::Timestamp::duration>(wall()); }};
    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)
    auto personality = create_personality_engine(memory, telemetry);
    auto mood = create_mood_engine(memory, telemetry, mood_now);
    /* The contact's standing over the same store and the same clock: the prompt's one read per reply and the third
       tail's proposal. */
    auto attitude = create_attitude_engine(memory, telemetry, mood_now);
    /* The one answer to "can she answer now", built over the shared night and the configured window: the proactive
       policy and the turn's gate are its only two readers, and both get this object, so there is one definition of
       the night and one of a conversation. */
    std::shared_ptr<IActivityEngine> activity = create_activity_engine(quiet_hours, presence, telemetry, calendar);
    /* The catalog's retrieval index: one object for the process, over the same client every generation uses, so the
       first lookup pays the embedding build and the turns after it reuse it. Built before `llm` moves into the
       pipeline. */
    auto tool_index = std::make_shared<ToolIndex>(llm);
    auto pipeline = std::make_shared<TurnPipeline>(
        bus, telemetry, std::move(llm), std::move(memory), std::make_shared<BudgetPromptBuilder>(),
        std::move(personality), std::move(mood), std::move(attitude), activity, std::move(prompt_source),
        ReplyStyle{brain.typos_enabled, make_typo_draw()}, delay, sleep, facts, husband_user_id, steady, wall,
        std::move(deferred), presence, next,
        /* The tool executor the app built: Brain holds the `core` query, so a call is a coroutine method here and the
           runner that answers it lives in another domain. `llm_tools` is the loop's round bound. */
        std::move(tools), llm_tools,
        /* Hearing's two halves, both the app's: the bytes are the channel's read side, the words the speech client;
           seeing's client beside them, the words of an image. */
        std::move(channel_queries), std::move(transcriber), std::move(describer),
        /* `brain.live_reply`: whether the reply is read as it is written and sent as consecutive messages; the
           retrieval index a catalog over the exposure bound is offered through; the nonce every frame of a turn's
           prompt is tagged with, the operating system's own draw; and one refill period of the chat's `sendMessage`
           quota, the floor the pause behind a later piece is moved up to. */
        brain.live_reply, std::move(tool_index), detail::make_random_nonce_fn(), rerank_enabled,
        std::move(confirmations), std::move(trace_writer), refill_period(message_rate));
    auto orchestrator = std::make_unique<Orchestrator>(bus, telemetry);
    /* The one lane, for every trigger: the batch is keyed by `(chat_id, trigger)`, so an inbound burst and a proactive
       turn of one chat are two batches and never one reply, and the husband's batch leaves before any other's — a
       proactive request has no sender, so it stays in the ordinary tier. */
    orchestrator->add_handler<core::events::TurnRequestEvent>(
        std::make_unique<TurnHandler>(std::move(pipeline)),
        /* limits */ {},
        [husband = husband_user_id](const core::events::TurnRequestEvent& turn) {
            return husband != 0 && !turn.messages.empty() && turn.messages.back().sender_user_id == husband;
        },
        [](const core::events::TurnRequestEvent& turn) {
            return BatchKey{turn.chat_id, static_cast<std::uint8_t>(turn.trigger)};
        });
    /* The proactive set: one policy for every producer, and the engine whose tick the run owns. The owner's chat is
       the husband's — a private chat's id is its user's — and the wall clock, the sleeper and the trace source are the
       production ones unless a test pinned them above. */
    auto policy = std::make_shared<ProactivePolicy>(proactive, std::move(activity));
    auto engine = create_proactive_engine(std::move(bus), std::move(telemetry), std::move(policy),
                                          static_cast<core::ChatId>(husband_user_id), wall, sleep,
                                          core::make_random_trace_id_fn());
    return BrainAssembly{std::move(orchestrator), std::move(engine)};
}

} // namespace aw::smlq_sfw::brain
