/** @file graph_rig.cpp E2eGraph: the production assembly with the scripted model, the injected clocks and, for a case
    that paces a reply, the pauses spent on the channel's own clock */

#include "graph_rig.hpp"

#include "storage/deferred_turn_store.hpp"

#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace e2e {

namespace storage = aw::smlq_sfw::infra::storage;
namespace tasks = aw::tpl::threading::tasks;

E2eGraph::E2eGraph(ChannelOptions options, GraphPacing pacing)
    : channel_(options),
      model_(std::make_shared<E2eModel>()),
      prompt_(std::make_shared<brain::testing::TestPromptSource>("you are a companion")) {
    auto deferred = storage::create_deferred_turn_store(channel_.db_path(), channel_.telemetry());
    if (!deferred) throw std::runtime_error("e2e: deferred store failed: " + deferred.error().message);
    deferred_ = std::move(*deferred);

    brain::OrchestratorDeps deps;
    deps.echo_delay = std::make_shared<brain::testing::FixedDelay>(pacing.echo_delay);
    deps.sleep = sleep_;
    deps.steady_clock = [fake = steady_] { return fake.t; };
    if (pacing.clocked_sleep) {
        /* One clock for both halves of the graph: the channel's own, made by the channel when the case brought none.
         * A pause asked of the sleeper is recorded and then spent on it, so by the next piece the chat's bucket
         * refilled by exactly what the turn waited. */
        const auto clock = channel_.clock();
        deps.sleep = [asked = sleep_.asked, mu = sleep_.mu, clock](std::chrono::milliseconds pause,
                                                                   aw::tpl::threading::CancellationToken token) {
            {
                std::scoped_lock lock(*mu);
                asked->push_back(pause);
            }
            clock->advance(pause);
            return tasks::detail::CancelableSleepAwaiter{std::chrono::milliseconds{0}, token};
        };
        deps.steady_clock = [clock] { return (*clock)(); };
    }
    deps.wall_clock = wall_;
    deps.calendar = brain::testing::utc_calendar;
    deps.to_unix = brain::testing::utc_to_unix;
    deps.next_quiet_end = [](std::chrono::system_clock::time_point) -> std::optional<core::Timestamp> {
        return std::nullopt;
    };

    core::FactsConfig facts;
    facts.enabled = false;
    core::BrainConfig reply;
    reply.typos_enabled = false;
    auto built = brain::create_orchestrator(channel_.bus(), channel_.telemetry(), model_, channel_.store(), deferred_,
                                            /*tools=*/nullptr, prompt_, kHusband, facts, reply, core::ProactiveConfig{},
                                            core::QuietHoursConfig{}, core::PresenceConfig{}, core::LlmToolsConfig{},
                                            channel_.queries(), /*transcriber=*/{}, /*describer=*/{}, deps,
                                            /*rerank_enabled=*/false, /*trace_writer=*/{}, /*confirmations=*/{},
                                            /* The chat's `sendMessage` quota, from the channel's own config. */
                                            options.config.message_rate);
    orchestrator_ = std::move(built.orchestrator);
    proactive_ = std::move(built.proactive);
    intake_ = std::make_unique<aw::smlq_sfw::app::wiring::TurnIntake>(channel_.bus());
    orchestrator_->start();
}

E2eGraph::~E2eGraph() {
    if (intake_) intake_->stop();
    if (orchestrator_) orchestrator_->stop();
}

std::vector<std::chrono::milliseconds> E2eGraph::asked_pauses() const {
    std::scoped_lock lock(*sleep_.mu);
    return *sleep_.asked;
}

} // namespace e2e
