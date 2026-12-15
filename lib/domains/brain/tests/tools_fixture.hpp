/** @file tools_fixture.hpp ScriptedLlm, ScriptedExecutor and Rig — the tool loop over a scripted model and executor,
    shared by the loop's cases and the retrieval metatool's */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_TOOLS_FIXTURE_HPP
#define BRAIN_TESTS_TOOLS_FIXTURE_HPP

/* The loop is driven directly, through the one handler a turn is the unit of: the production pipeline with the
   model, the executor, the clock, the store and the bus injected. The model is scripted turn by turn and can script
   its embeddings, because a retrieval lookup ranks the catalog by them. */

#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/tools/executor.hpp"
#include "core/trace/turn_trace.hpp"
#include "core/trace_id.hpp"

#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"
#include "tools/tool_index.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::testing::tooled {

namespace ch = aw::smlq_sfw::core::channel;
namespace cllm = aw::smlq_sfw::core::llm;
namespace events = aw::smlq_sfw::core::events;
namespace tasks = aw::tpl::threading::tasks;
namespace btesting = aw::smlq_sfw::brain::testing;

/* The model, scripted turn by turn: one scripted answer per reply call, then a plain reply. Every request's messages
   and tools are kept, because the replay and the exposure are what half these cases are about. A hook runs after each
   reply call, which is how a case advances the loop's clock or cancels the turn at a chosen round. `embed_of` scripts
   the embeddings, which is what makes a retrieval ranking a case's choice. */
struct ScriptedLlm final : cllm::ILLMClient {
    std::vector<cllm::GenerateResponse> replies;
    std::vector<std::vector<cllm::ChatMessage>> seen;
    std::vector<std::vector<core::ToolSpec>> exposed;
    std::function<void()> after_reply;
    std::function<std::expected<std::vector<float>, core::Error>(std::string_view)> embed_of;
    std::atomic<int> reply_calls{0};
    std::atomic<int> mood_calls{0};
    std::atomic<int> streams{0};
    std::atomic<int> embeds{0};
    std::vector<std::string> embedded;

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken) override {
        if (request.response_schema == cllm::ResponseSchema::attitude) {
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralAttitudeAnswer}};
        }
        if (request.response_schema == cllm::ResponseSchema::mood) {
            ++mood_calls;
            co_return cllm::GenerateResponse{
                .reply = {}, .tool_calls = {}, .text = std::string{btesting::kNeutralMoodAnswer}};
        }
        const auto index = reply_calls.fetch_add(1);
        seen.push_back(request.messages);
        exposed.push_back(request.tools);
        if (after_reply) after_reply();
        if (static_cast<std::size_t>(index) < replies.size()) co_return replies.at(static_cast<std::size_t>(index));
        co_return cllm::GenerateResponse{.reply = "model says hi", .tool_calls = {}, .text = {}};
    }

    /* A stream reaches the interface's default — the buffered reply as one delta — and is counted: which turns the
       loop asks as a stream is what the cases read. */
    [[nodiscard]] tasks::Task<std::expected<std::string, core::Error>>
    generate_streaming(cllm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                       cllm::delta_fn on_delta) override {
        ++streams;
        co_return co_await cllm::ILLMClient::generate_streaming(std::move(request), cancel, std::move(on_delta));
    }

    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest request) override {
        ++embeds;
        embedded.push_back(request.input);
        auto vector = embed_of ? embed_of(request.input)
                               : std::expected<std::vector<float>, core::Error>{std::vector<float>{1.0F, 0.0F}};
        if (!vector) co_return std::unexpected(std::move(vector.error()));
        co_return cllm::EmbeddingResponse{.model = "scripted-embed", .vector = std::move(*vector)};
    }
};

/* The executor, scripted: the catalog it lists and one answer per call, with the failure a case scripts. It records
   every invocation, which is how a bound that stopped a call is observed. */
struct ScriptedExecutor final : core::IToolExecutor {
    core::ToolCatalog catalog;
    std::vector<core::ToolInvocation> invocations;
    std::function<std::string(const core::ToolInvocation&)> answer;
    std::function<std::optional<core::ErrorCode>(const core::ToolInvocation&)> fail;
    std::function<bool(const core::ToolInvocation&)> confirmation;

    [[nodiscard]] core::ToolCatalog list_tools(core::TraceId) const override { return catalog; }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, aw::tpl::threading::CancellationToken) override {
        invocations.push_back(invocation);
        if (const auto code = fail ? fail(invocation) : std::nullopt) {
            co_return std::unexpected(core::Error{*code, "scripted failure", invocation.trace_id});
        }
        auto result =
            core::ToolResult{invocation.call.id, answer ? answer(invocation) : std::string{R"({"ok":true})"}, false};
        if (confirmation && confirmation(invocation)) {
            result.content = R"({"error":"confirmation required","code":"confirmation_required"})";
            result.is_error = true;
            result.confirmation_required = true;
        }
        co_return result;
    }
};

/* The turn's journal, recorded in memory: one `tool_exec` per executed call and the checkpoint's `confirm_interrupt`,
   names only. */
struct RecordingTrace final : core::ITurnTraceWriter {
    std::vector<core::TurnStep> steps;

    void record(core::TurnStep step) override { steps.push_back(std::move(step)); }
    void stop() override {}

    [[nodiscard]] std::vector<core::TurnStep> of(core::TurnStepKind kind) const {
        std::vector<core::TurnStep> chosen;
        for (const auto& step : steps)
            if (step.kind == kind) chosen.push_back(step);
        return chosen;
    }
};

/* One scripted turn: the text it wrote and the calls it asked for. A call's id is the test's, so a missing or
   repeated one is a case's own choice. */
inline cllm::GenerateResponse turn(std::string reply, std::vector<core::ToolCall> calls) {
    cllm::GenerateResponse answer;
    answer.reply = std::move(reply);
    answer.tool_calls = std::move(calls);
    return answer;
}

inline core::ToolCall call(std::string id, std::string name, std::string arguments = R"({"q":"x"})") {
    return core::ToolCall{std::move(id), std::move(name), std::move(arguments)};
}

inline core::ToolSpec spec(std::string name, std::size_t description_chars = 20, std::string tags = {}) {
    return core::ToolSpec{std::move(name), std::string(description_chars, 'd'), R"({"type":"object"})",
                          std::move(tags)};
}

inline events::TurnRequestEvent turn_event(std::string text = "hello", std::string_view trace = "0123456789abcdef") {
    ch::MessageReceivedEvent evt;
    evt.trace_id = std::string{trace};
    evt.message.chat_id = 77;
    evt.message.message_id = 5;
    evt.message.sender_user_id = 424242;
    evt.message.text = std::move(text);
    return events::request_for(evt);
}

/* The tool message a request carried for `call_id`, or empty. The replay is what the model is handed next, so it is
   the honest place to read a result from. */
inline std::string tool_content(const std::vector<cllm::ChatMessage>& messages, const std::string& call_id) {
    for (const auto& message : messages) {
        if (message.role == "tool" && message.tool_call_id == call_id) return message.content;
    }
    return {};
}

/* The pipeline over the scripted pieces, driven directly through the one handler: the rig a turn is the unit of. The
   index is one object for the rig, as it is one for the process, so a case sees the lazy build once. */
struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<ScriptedLlm> llm = std::make_shared<ScriptedLlm>();
    std::shared_ptr<ScriptedExecutor> executor = std::make_shared<ScriptedExecutor>();
    std::shared_ptr<btesting::RecordingTelemetry> telemetry = std::make_shared<btesting::RecordingTelemetry>();
    std::shared_ptr<btesting::FakeClock> clock = std::make_shared<btesting::FakeClock>();
    std::shared_ptr<btesting::NullMemoryStore> memory = std::make_shared<btesting::NullMemoryStore>();
    std::shared_ptr<btesting::TestPromptSource> prompt_source =
        std::make_shared<btesting::TestPromptSource>("companion");
    std::shared_ptr<ToolIndex> index = std::make_shared<ToolIndex>(llm);
    btesting::RecordingSleep sleep;
    /* The owner whose answer the checkpoint accepts, the text of the message the next run sends, and the two fakes the
       checkpoint's cases install. */
    core::UserId husband = 0;
    std::string message_text = "hello";
    std::shared_ptr<core::IConfirmationCheckpoint> confirmations;
    std::shared_ptr<RecordingTrace> trace;
    /* A production-shaped executor (the management tools over a real gate) for the cases that drive one; empty keeps
       the scripted one above. `trace_id` is the trace the next run carries, a fresh turn id in production. */
    std::shared_ptr<core::IToolExecutor> real_tools;
    std::string trace_id = "0123456789abcdef";
    std::mutex mu;
    std::vector<ch::SendMessageCommand> msgs;
    aw::tobus::Subscription sub;

    Rig() {
        sub = bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](ch::SendMessageCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(mu);
                msgs.push_back(std::move(cmd));
                co_return;
            });
    }

    [[nodiscard]] std::unique_ptr<TurnHandler> handler(std::int32_t rounds) const {
        return std::make_unique<TurnHandler>(std::make_shared<TurnPipeline>(
            bus, telemetry, llm, memory, std::make_shared<BudgetPromptBuilder>(),
            create_personality_engine(memory, telemetry), btesting::make_mood_engine(memory, telemetry),
            btesting::make_attitude_engine(memory, telemetry), btesting::make_activity_engine(telemetry), prompt_source,
            ReplyStyle{false, {}}, std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, husband, [clock = clock] { return clock->t; },
            btesting::FixedWallClock{}, std::shared_ptr<core::IDeferredTurnStore>{}, core::PresenceConfig{},
            next_quiet_end_fn{}, real_tools ? real_tools : std::shared_ptr<core::IToolExecutor>{executor},
            core::LlmToolsConfig{.max_rounds = rounds}, std::shared_ptr<core::channel::IChannelQueries>{},
            std::shared_ptr<core::media::ITranscriber>{}, std::shared_ptr<core::media::IImageDescriber>{},
            /*live_reply=*/true, index, nonce_fn{},
            /*rerank_enabled=*/false, confirmations, trace));
    }

    /* One turn, run to completion. `cancel` lets a case cut the loop from inside the fake model. */
    std::exception_ptr run(std::int32_t rounds, aw::tpl::threading::CancellationTokenSource& cancel) const {
        std::exception_ptr failure;
        tasks::TaskGroup group;
        /* The handler owns the pipeline the coroutine runs on: it has to outlive the spawn. */
        const auto owner = handler(rounds);
        tasks::co_spawn(group,
                        owner->handle_batch(std::deque<events::TurnRequestEvent>{turn_event(message_text, trace_id)},
                                            cancel.token()),
                        [&failure](std::exception_ptr e) { failure = e; });
        group.wait();
        bus->drain().wait();
        return failure;
    }

    std::vector<std::string> published() {
        std::scoped_lock lock(mu);
        std::vector<std::string> texts;
        texts.reserve(msgs.size());
        for (const auto& message : msgs)
            texts.push_back(message.message.text);
        return texts;
    }
};

} // namespace aw::smlq_sfw::brain::testing::tooled

#endif // BRAIN_TESTS_TOOLS_FIXTURE_HPP
