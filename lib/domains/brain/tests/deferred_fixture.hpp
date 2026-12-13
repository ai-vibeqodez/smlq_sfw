/** @file deferred_fixture.hpp Rig, DeferredStore and the scripted stores the deferred queue's two test files share —
    the sleep gate's pipeline and the tick that resumes it */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef BRAIN_TESTS_DEFERRED_FIXTURE_HPP
#define BRAIN_TESTS_DEFERRED_FIXTURE_HPP

/* Test support for Presence's deferred queue, split from the cases so `test_deferred.cpp` (the sleep gate) and
   `test_deferred_tick.cpp` (the due read) are each one responsibility. Lives in tests/: the production set of injected
   collaborators with every real-time and random element replaced by a deterministic one. */

#include "brain/deferred.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/channel/queries.hpp"
#include "core/config/facts.hpp"
#include "core/events/channel.hpp"
#include "core/media/imedia.hpp"
#include "core/events/turn.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"
#include "turn/deferred_scheduler.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain::testing::deferred {

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;
namespace cllm = aw::smlq_sfw::core::llm;
namespace ch = aw::smlq_sfw::core::channel;
namespace events = aw::smlq_sfw::core::events;
namespace tasks = aw::tpl::threading::tasks;
namespace btesting = aw::smlq_sfw::brain::testing;

/* The chat the gate is asked about; a deferred turn's id is its own, so nothing else is pinned. */
constexpr core::ChatId kChat = 424242;
constexpr core::UserId kSender = 77;

/* Runs one coroutine to completion on a group of its own and answers the exception it raised: `Task<void>` carries no
   result to wait on, and the test thread is not a coroutine. */
inline std::exception_ptr wait_for(tasks::Task<void> task) {
    tasks::TaskGroup group;
    std::exception_ptr failure;
    tasks::co_spawn(group, std::move(task), [&failure](std::exception_ptr ep) { failure = ep; });
    group.wait();
    return failure;
}

/* One instant of a case as the store's timestamp; every case names its times in UTC, which the rig's calendar reads
   back as itself. */
inline core::Timestamp ts(std::chrono::system_clock::time_point at) {
    return std::chrono::time_point_cast<core::Timestamp::duration>(at);
}

/* One message of a burst: the sender and the text the row must keep. */
inline ch::IncomingMessage message(core::MessageId id, std::string text,
                                   std::chrono::system_clock::time_point received) {
    return ch::IncomingMessage{kChat, id, kSender, ts(received), std::move(text), std::nullopt};
}

/* The production due time over the test's UTC calendar: the pipeline's one seam, fixed to a zone a case can check by
   hand. */
inline brain::next_quiet_end_fn due_next_morning(core::QuietHoursConfig quiet = {}) {
    return [quiet](std::chrono::system_clock::time_point now) {
        return brain::next_quiet_end(quiet, now, btesting::utc_calendar, btesting::utc_to_unix);
    };
}

/* Counts every answer the model is asked for; the gate must ask for none. */
struct Model final : cllm::ILLMClient {
    std::atomic<int> calls{0};

    [[nodiscard]] tasks::Task<std::expected<cllm::GenerateResponse, core::Error>>
    generate(cllm::GenerateRequest /*request*/, aw::tpl::threading::CancellationToken) override {
        calls.fetch_add(1);
        co_return cllm::GenerateResponse{.reply = "ответ", .tool_calls = {}, .text = {}};
    }
    [[nodiscard]] tasks::Task<std::expected<cllm::EmbeddingResponse, core::Error>>
    embed(cllm::EmbeddingRequest request) override {
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "no embeddings here", request.trace_id});
    }
};

/* The conversation store's one read: `history` is what `recent` answers, newest first as the store returns it. */
struct Store final : btesting::NullMemoryStore {
    std::mutex mu;
    std::vector<core::MemoryMessage> history;

    [[nodiscard]] tasks::Task<std::expected<std::vector<core::MemoryMessage>, core::Error>>
    recent(core::TraceId, core::ChatId, std::size_t limit) override {
        std::scoped_lock lock(mu);
        std::vector<core::MemoryMessage> rows(
            history.begin(), history.begin() + static_cast<std::ptrdiff_t>(std::min(history.size(), limit)));
        co_return rows;
    }
};

/* The queue as a case scripts it: the rows it holds, the rows written and deleted, and one failure it can be told to
   answer with. Every call is recorded so a test can assert the gate and the tick did what they say. */
struct DeferredStore final : core::IDeferredTurnStore {
    std::mutex mu;
    std::vector<core::DeferredTurn> rows;
    std::vector<core::DeferredTurn> saved;
    std::vector<core::DeferredTurn> removed;
    int due_calls = 0;
    std::optional<core::ErrorCode> save_failure;
    std::optional<core::ErrorCode> due_failure;
    std::optional<core::ErrorCode> remove_failure;

    [[nodiscard]] tasks::Task<std::expected<void, core::Error>> save(core::TraceId trace_id,
                                                                     core::DeferredTurn turn) override {
        if (save_failure) co_return std::unexpected(core::Error{*save_failure, "scripted save failure", trace_id});
        std::scoped_lock lock(mu);
        saved.push_back(turn);
        rows.push_back(turn);
        co_return std::expected<void, core::Error>{};
    }

    [[nodiscard]] tasks::Task<std::expected<std::vector<core::DeferredTurn>, core::Error>>
    due(core::TraceId trace_id, core::Timestamp now) override {
        if (due_failure) co_return std::unexpected(core::Error{*due_failure, "scripted due failure", trace_id});
        std::scoped_lock lock(mu);
        ++due_calls;
        std::vector<core::DeferredTurn> answer;
        for (const auto& row : rows)
            if (row.due_at <= now) answer.push_back(row);
        std::ranges::sort(answer, [](const core::DeferredTurn& left, const core::DeferredTurn& right) {
            if (left.chat_id != right.chat_id) return left.chat_id < right.chat_id;
            if (left.received_at != right.received_at) return left.received_at < right.received_at;
            return left.message_id < right.message_id;
        });
        co_return answer;
    }

    [[nodiscard]] tasks::Task<std::expected<std::size_t, core::Error>>
    remove(core::TraceId trace_id, std::vector<core::DeferredTurn> to_remove) override {
        if (remove_failure)
            co_return std::unexpected(core::Error{*remove_failure, "scripted remove failure", trace_id});
        std::scoped_lock lock(mu);
        std::size_t gone = 0;
        for (const auto& target : to_remove) {
            const auto before = rows.size();
            std::erase_if(rows, [&target](const core::DeferredTurn& row) {
                return row.chat_id == target.chat_id && row.message_id == target.message_id;
            });
            gone += before - rows.size();
            removed.push_back(target);
        }
        co_return gone;
    }

    [[nodiscard]] tasks::Task<std::expected<std::size_t, core::Error>> pending(core::TraceId) override {
        std::scoped_lock lock(mu);
        co_return rows.size();
    }
};

/* What the bus delivered: a command's or a request's fields are only readable while the delivery holds the lock. */
struct Capture {
    std::mutex mu;
    std::vector<ch::SendMessageCommand> replies;
    std::vector<ch::SendTypingCommand> typings;
    std::vector<events::TurnRequestEvent> turns;
};

/* The production shape with every real-time element replaced: the one pipeline over the queue, the one tick over the
   same queue, and the bus's three captures. */
struct Rig {
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<Capture> cap = std::make_shared<Capture>();
    std::shared_ptr<btesting::RecordingTelemetry> telemetry = std::make_shared<btesting::RecordingTelemetry>();
    std::shared_ptr<Store> store = std::make_shared<Store>();
    std::shared_ptr<DeferredStore> deferred = std::make_shared<DeferredStore>();
    std::shared_ptr<Model> model = std::make_shared<Model>();
    btesting::RecordingSleep sleep;
    aw::tpl::threading::CancellationTokenSource cancel;
    std::vector<aw::tobus::Subscription> subscriptions;

    Rig() {
        const auto capture = cap;
        subscriptions.push_back(bus->subscribe<ch::SendMessageCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendMessageCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(capture->mu);
                capture->replies.push_back(std::move(cmd));
                co_return;
            }));
        subscriptions.push_back(bus->subscribe<ch::SendTypingCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](ch::SendTypingCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(capture->mu);
                capture->typings.push_back(cmd);
                co_return;
            }));
        subscriptions.push_back(bus->subscribe<events::TurnRequestEvent>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [capture](events::TurnRequestEvent turn) -> tasks::Task<void> {
                std::scoped_lock lock(capture->mu);
                capture->turns.push_back(std::move(turn));
                co_return;
            }));
    }

    /* `channel_queries` and `transcriber` are hearing's two halves and `describer` seeing's client, absent in a case that
       is not about media: the gate runs after those two stages and before every other one, so a case about the queue
       alone needs none of them. */
    [[nodiscard]] std::shared_ptr<brain::TurnPipeline>
    make_pipeline(core::PresenceConfig presence, std::chrono::system_clock::time_point wall,
                  brain::next_quiet_end_fn next = due_next_morning(),
                  std::shared_ptr<core::channel::IChannelQueries> channel_queries = {},
                  std::shared_ptr<core::media::ITranscriber> transcriber = {},
                  std::shared_ptr<core::media::IImageDescriber> describer = {}) const {
        return std::make_shared<brain::TurnPipeline>(
            bus, telemetry, model, store, std::make_shared<brain::BudgetPromptBuilder>(),
            brain::create_personality_engine(store, telemetry), btesting::make_mood_engine(store, telemetry),
            btesting::make_attitude_engine(store, telemetry), btesting::make_activity_engine(telemetry),
            std::make_shared<btesting::TestPromptSource>("you are a companion"), brain::ReplyStyle{false, {}},
            std::make_shared<btesting::FixedDelay>(std::chrono::milliseconds{0}), sleep,
            core::FactsConfig{.enabled = false}, core::UserId{}, btesting::FakeClock{}, btesting::FixedWallClock{wall},
            deferred, presence, std::move(next), std::shared_ptr<core::IToolExecutor>{}, core::LlmToolsConfig{},
            std::move(channel_queries), std::move(transcriber), std::move(describer));
    }

    [[nodiscard]] std::unique_ptr<brain::DeferredTurnScheduler>
    make_scheduler(core::PresenceConfig presence, std::chrono::system_clock::time_point now) const {
        return std::make_unique<brain::DeferredTurnScheduler>(
            bus, deferred, store, telemetry, presence, [now] { return now; },
            core::make_trace_id_fn(std::make_shared<core::SequentialTraceIdSource>()), sleep);
    }

    /* One turn to completion on this rig's token, then a drain: the exception a stop would raise, or null. */
    [[nodiscard]] std::exception_ptr run(const std::shared_ptr<brain::TurnPipeline>& pipeline,
                                         brain::TurnInput input) const {
        const auto failure = wait_for(pipeline->run(std::move(input), cancel.token()));
        bus->drain().wait();
        return failure;
    }

    [[nodiscard]] std::size_t sent() const {
        std::scoped_lock lock(cap->mu);
        return cap->replies.size();
    }
    [[nodiscard]] std::size_t typed() const {
        std::scoped_lock lock(cap->mu);
        return cap->typings.size();
    }
};

/* A stored message as the conversation's `recent` answers it. */
inline core::MemoryMessage stored(core::MessageId id, std::string text, core::MessageDirection direction,
                                  std::chrono::system_clock::time_point at) {
    core::MemoryMessage value;
    value.chat_id = kChat;
    value.message_id = id;
    value.sender_user_id = kSender;
    value.direction = direction;
    value.text = std::move(text);
    value.created_at = ts(at);
    return value;
}

/* One queued row: what the gate writes, and what a restart finds on disk. */
inline core::DeferredTurn queued(core::ChatId chat, core::MessageId id, std::string text,
                                 std::chrono::system_clock::time_point received,
                                 std::chrono::system_clock::time_point due) {
    core::DeferredTurn row;
    row.chat_id = chat;
    row.message_id = id;
    row.sender_user_id = kSender;
    row.trace_id = core::SequentialTraceIdSource::for_index(99);
    row.text = std::move(text);
    row.received_at = ts(received);
    row.due_at = ts(due);
    row.created_at = ts(received);
    return row;
}

/* 2026-01-15 23:30 is night; 2026-01-16 08:00 is the morning the window ends. */
constexpr int kNightDay = 15;
constexpr int kMorningDay = 16;

} // namespace aw::smlq_sfw::brain::testing::deferred

#endif // BRAIN_TESTS_DEFERRED_FIXTURE_HPP
