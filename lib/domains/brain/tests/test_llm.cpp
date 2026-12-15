/** @file test_llm.cpp the reply path: trace and reply_to after typing, the prompt, the pause, the fallback */

#include "brain/orchestrator.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "handlers/echo_handler.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "testing.hpp"
#include "llm_fixture.hpp"

#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace btesting = aw::smlq_sfw::brain::testing;
using btesting::event;
using btesting::ping;
using btesting::ping_trace;
using btesting::Rig;
using btesting::stored;

namespace aw::smlq_sfw::brain {

TEST_CASE("brain: llm reply carries the trace, the chat and reply_to, after the typing indicator", "[brain][llm]") {
    Rig r;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->typing.size() == 1);
    REQUIRE(r.cap->typing.at(0).chat_id == 77);
    REQUIRE(r.cap->msgs.size() == 1);
    REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    REQUIRE(r.cap->msgs.at(0).message.chat_id == 77);
    REQUIRE(r.cap->msgs.at(0).message.reply_to_message_id == 5);
    REQUIRE(r.cap->msgs.at(0).trace_id == ping_trace());
    REQUIRE(r.telemetry->observed == 1);
    REQUIRE(r.telemetry->llm_requests == 1);
    REQUIRE(r.telemetry->last_llm_status.load() == core::LlmStatus::ok);
    REQUIRE(r.telemetry->generations == 1);
}

/* The prompt is the system text the composition root chose, then the husband's message — nothing else: no
   context, because nothing stores a conversation until Beta 1. The trace crosses the LLM seam unchanged. */
TEST_CASE("brain: the model is asked with the system prompt and the message, under the message's trace",
          "[brain][llm]") {
    Rig r;
    r.prompt_source->set("you are SmlqSfw");
    auto brain = r.make_brain(std::chrono::milliseconds{0});
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock lk(r.llm->mu);
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.llm->last_trace == ping_trace());
    REQUIRE(r.llm->last_messages.size() == 2);
    REQUIRE(r.llm->last_messages.at(0).role == "system");
    REQUIRE(r.llm->last_messages.at(0).content.starts_with("you are SmlqSfw\n\nКто говорит: "));
    REQUIRE(r.llm->last_messages.at(1).role == "user");
    REQUIRE(r.llm->last_messages.at(1).content == "hello");
}

/* The Alpha 1 presence pause survives the model: the delay the policy picks is slept before the model is asked,
   and the typing indicator is already on the bus while the pause runs. */
TEST_CASE("brain: llm sleeps the policy's delay after typing and before asking the model", "[brain][llm]") {
    Rig r;
    auto brain = r.make_brain(std::chrono::milliseconds{4242});
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(*r.sleep.asked == std::vector<std::chrono::milliseconds>{std::chrono::milliseconds{4242}});
    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->typing.size() == 1);
    REQUIRE(r.llm->reply_calls.load() == 1);
}

/* A generation that fails after the client's own retries is still answered: silence would leave a question
   hanging. The fallback is the fixed text, under the same trace, and the failure is logged as an Error. */
TEST_CASE("brain: a failed generation publishes the fallback reply and logs the error", "[brain][llm]") {
    btesting::LogCapture logs;
    Rig r;
    r.llm->fail_with = core::ErrorCode::llm_unavailable;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->msgs.size() == 1);
    REQUIRE(r.cap->msgs.at(0).message.text == TurnPipeline::kFallbackReply);
    REQUIRE(r.cap->msgs.at(0).trace_id == ping_trace());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::err, "llm failed").empty());
    /* The completion is counted and timed even though it produced no reply: the fallback must not read as a
       generated answer on /metrics. */
    REQUIRE(r.telemetry->llm_requests == 1);
    REQUIRE(r.telemetry->last_llm_status.load() == core::LlmStatus::unavailable);
    REQUIRE(r.telemetry->generations == 1);
}

/* The status label is the error code the client failed with — the same word the Error line carries — so an
   operator can take a spike on one series straight to its log lines. */
/* One burst, one answer: the runner hands the whole batch over once, so three messages cost one typing indicator,
   one presence pause, one generation and one reply — to the last message, with the earlier ones as context. */
TEST_CASE("brain: a burst is answered once by its last message, with one typing and one pause",
          "[brain][llm][RULE-BRAIN-02][RULE-MEMORY-04]") {
    Rig r;
    auto handler = r.make_handler(std::chrono::milliseconds{4242});
    aw::tpl::threading::CancellationTokenSource cancel;
    aw::tpl::threading::tasks::TaskGroup group;
    aw::tpl::threading::tasks::co_spawn(
        group,
        handler->handle_batch(std::deque<events::TurnRequestEvent>{event(1, "one"), event(2, "two"), event(3, "three")},
                              cancel.token()),
        [](std::exception_ptr) {});
    group.wait();
    r.bus->drain().wait();

    REQUIRE(*r.sleep.asked == std::vector<std::chrono::milliseconds>{std::chrono::milliseconds{4242}});
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.memory->reads.load() == 1);
    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->typing.size() == 1);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.reply_to_message_id == 3);
    }
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4);
    REQUIRE(r.llm->last_messages.at(0).role == "system");
    REQUIRE(r.llm->last_messages.at(1).content == "one");
    REQUIRE(r.llm->last_messages.at(2).content == "two");
    REQUIRE(r.llm->last_messages.at(3).content == "three");
}

/* A store that cannot answer is the store's own Error and counter: the reply goes out from the system text and the
   burst alone, never silence. */
TEST_CASE("brain: a failed history read is answered from the system text and the burst alone",
          "[brain][llm][RULE-MEMORY-02][E2E-MEMORY-05]") {
    Rig r;
    r.memory->fail = true;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->reads.load() == 1);
    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    }
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 2);
    REQUIRE(r.llm->last_messages.at(0).role == "system");
    REQUIRE(r.llm->last_messages.at(1).content == "hello");
}

/* The stored window is chronological turns: an outgoing message is the assistant, an incoming one the user, and the
   current message comes last. */
TEST_CASE("brain: the stored window reaches the model as alternating turns before the current message",
          "[brain][llm][RULE-MEMORY-04]") {
    Rig r;
    r.memory->history.push_back(stored(11, "her earlier reply", core::MessageDirection::outgoing));
    r.memory->history.push_back(stored(10, "his earlier question", core::MessageDirection::incoming));
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4);
    REQUIRE(r.llm->last_messages.at(1).role == "user");
    REQUIRE(r.llm->last_messages.at(1).content == "his earlier question");
    REQUIRE(r.llm->last_messages.at(2).role == "assistant");
    REQUIRE(r.llm->last_messages.at(2).content == "her earlier reply");
    REQUIRE(r.llm->last_messages.at(3).role == "user");
    REQUIRE(r.llm->last_messages.at(3).content == "hello");
}

TEST_CASE("brain: a failed generation is reported under the code it failed with", "[brain][llm]") {
    const std::array pairs{std::pair{core::ErrorCode::llm_timeout, core::LlmStatus::timeout},
                           std::pair{core::ErrorCode::llm_stream_timeout, core::LlmStatus::timeout},
                           std::pair{core::ErrorCode::llm_rate_limited, core::LlmStatus::rate_limited},
                           std::pair{core::ErrorCode::llm_invalid_response, core::LlmStatus::invalid_response}};
    for (const auto& [code, status] : pairs) {
        Rig r;
        r.llm->fail_with = code;
        auto brain = r.make_brain();
        brain->start();
        r.publish_and_settle(*brain, ping());

        REQUIRE(r.telemetry->llm_requests == 1);
        REQUIRE(r.telemetry->last_llm_status.load() == status);
    }
}

/* A short follow-up is rewritten before the query is embedded: one bounded generate over the last three turns, its
   answer trimmed and unquoted, and the embedding runs on that answer. The request and its answer never reach a log. */
TEST_CASE("brain: a short follow-up is rewritten into the query it embeds",
          "[brain][llm][RULE-MEMORY-05][E2E-MEMORY-09]") {
    btesting::LogCapture logs;
    Rig r;
    r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
    r.memory->history.push_back(stored(1, "we talked about the car", core::MessageDirection::incoming));
    r.llm->rewrite_answer = "  «что было вчера»\n\n";
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, event(5, "а как там вчерашнее?"));

    REQUIRE(r.llm->rewrite_calls.load() == 1);
    REQUIRE(r.llm->embed_calls.load() == 1);
    {
        std::scoped_lock ll(r.llm->mu);
        REQUIRE(r.llm->embedded.front() == "что было вчера");
        REQUIRE(r.llm->last_rewrite_request.has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
        const auto& request = r.llm->last_rewrite_request.value();
        REQUIRE(request.bound.has_value());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) — the REQUIRE above is the check; Catch2's macro is opaque
        const auto& bound = request.bound.value();
        REQUIRE(bound.timeout == std::chrono::milliseconds{5'000});
        REQUIRE(bound.retries == 0);
        REQUIRE(request.messages.size() == 3);
        REQUIRE(request.messages.at(0).role == "system");
        REQUIRE(request.messages.at(0).content == "companion");
        REQUIRE(request.messages.at(1).role == "system");
        REQUIRE(request.messages.at(1).content.contains("Перепиши последнюю строку"));
        REQUIRE(request.messages.at(2).role == "user");
        REQUIRE(request.messages.at(2).content == "we talked about the car\nhow was the day\nа как там вчерашнее?");
    }
    REQUIRE(r.telemetry->rewrite_ok.load() == 1);
    REQUIRE(r.telemetry->rewrite_fallback.load() == 0);
    REQUIRE(r.telemetry->rewrite_skipped.load() == 0);
    for (const auto& line : logs.lines()) {
        REQUIRE_FALSE(line.contains("что было вчера"));
        REQUIRE_FALSE(line.contains("вчерашнее"));
    }
}

/* A failed call, an empty answer, one over 300 code points or one with a second non-empty line is refused with one
   Warn and the raw query is embedded — a rewrite may cost recall quality, never the reply. */
TEST_CASE("brain: a refused rewrite falls back to the raw query", "[brain][llm][RULE-MEMORY-05]") {
    struct Case {
        std::optional<core::ErrorCode> fail_with;
        std::string answer;
    };
    const std::array<Case, 4> cases{{
        {core::ErrorCode::llm_unavailable, "anything"},
        {std::nullopt, ""},
        {std::nullopt, std::string(301, 'x')},
        {std::nullopt, "first line\nsecond line"},
    }};
    for (const auto& one : cases) {
        btesting::LogCapture logs;
        Rig r;
        r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
        r.llm->rewrite_fail_with = one.fail_with;
        r.llm->rewrite_answer = one.answer;
        auto brain = r.make_brain();
        brain->start();
        r.publish_and_settle(*brain, event(5, "а как там вчерашнее?"));

        REQUIRE(r.llm->rewrite_calls.load() == 1);
        REQUIRE(r.llm->embed_calls.load() == 1);
        {
            std::scoped_lock ll(r.llm->mu);
            REQUIRE(r.llm->embedded.front() == "how was the day\nа как там вчерашнее?");
        }
        REQUIRE(r.telemetry->rewrite_ok.load() == 0);
        REQUIRE(r.telemetry->rewrite_fallback.load() == 1);
        REQUIRE(r.telemetry->rewrite_skipped.load() == 0);
        std::size_t warnings = 0;
        for (const auto& line : logs.lines()) {
            if (line.starts_with("[warning] ") && line.contains("brain: query rewrite")) {
                ++warnings;
                REQUIRE_FALSE(line.contains("а как там"));
                if (!one.answer.empty()) REQUIRE_FALSE(line.contains(one.answer));
            }
        }
        REQUIRE(warnings == 1);
        {
            std::scoped_lock lk(r.cap->mu);
            REQUIRE(r.cap->msgs.size() == 1);
            REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        }
    }
}

/* Seven words already name what they ask: no rewrite call, the raw query is embedded and the outcome is skipped. */
TEST_CASE("brain: a long follow-up is not rewritten", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, event(5, "one two three four five six seven"));

    REQUIRE(r.llm->rewrite_calls.load() == 0);
    REQUIRE(r.llm->embed_calls.load() == 1);
    {
        std::scoped_lock ll(r.llm->mu);
        REQUIRE(r.llm->embedded.front() == "how was the day\none two three four five six seven");
    }
    REQUIRE(r.telemetry->rewrite_ok.load() == 0);
    REQUIRE(r.telemetry->rewrite_fallback.load() == 0);
    REQUIRE(r.telemetry->rewrite_skipped.load() == 1);
}

/* The recall gate's skip runs neither the rewrite nor the embedding. */
TEST_CASE("brain: a low-information turn runs no rewrite", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, event(5, "ok"));

    REQUIRE(r.llm->rewrite_calls.load() == 0);
    REQUIRE(r.llm->embed_calls.load() == 0);
    REQUIRE(r.telemetry->rewrite_ok.load() == 0);
    REQUIRE(r.telemetry->rewrite_fallback.load() == 0);
    REQUIRE(r.telemetry->rewrite_skipped.load() == 1);
}

/* Shutdown during the rewrite ends the turn before the second model call: no embedding, no reply. */
TEST_CASE("brain: a cancelled rewrite stops before the embedding", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
    r.llm->rewrite_answer = "что было вчера";
    aw::tpl::threading::CancellationTokenSource cancel;
    r.llm->on_rewrite = [&cancel] { cancel.cancel(); };
    auto handler = r.make_handler(std::chrono::milliseconds{0});
    aw::tpl::threading::tasks::TaskGroup group;
    aw::tpl::threading::tasks::co_spawn(
        group,
        handler->handle_batch(std::deque<events::TurnRequestEvent>{event(5, "а как там вчерашнее?")}, cancel.token()),
        [](std::exception_ptr) {});
    group.wait();
    r.bus->drain().wait();

    REQUIRE(r.llm->rewrite_calls.load() == 1);
    REQUIRE(r.llm->embed_calls.load() == 0);
    REQUIRE(r.llm->reply_calls.load() == 0);
    std::scoped_lock lk(r.cap->mu);
    REQUIRE(r.cap->msgs.empty());
}

/* The reranker reorders the top sixteen cosine candidates before the eight windows are read, and the window anchors
   follow that order. The scores are aligned with the input texts; a frame keeps its rerank score for the builder. */
TEST_CASE("brain: recall reranks its candidates before the windows", "[brain][llm][RULE-MEMORY-05]") {
    btesting::LogCapture logs;
    Rig r;
    r.rerank_enabled = true;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(1, "one", core::MessageDirection::incoming), 0.9F});
    r.memory->hits.push_back({stored(2, "two", core::MessageDirection::incoming), 0.8F});
    r.memory->hits.push_back({stored(3, "three", core::MessageDirection::incoming), 0.7F});
    r.llm->rewrite_answer = "что было";
    r.llm->rerank_scores = {0.1F, 0.9F, 0.5F};
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, event(5, "напомни"));

    REQUIRE(r.memory->last_search_limit.load() == TurnPipeline::kRerankCandidates);
    REQUIRE(r.llm->rerank_calls.load() == 1);
    REQUIRE(r.llm->last_rerank_query == "что было");
    REQUIRE(r.llm->last_rerank_texts == std::vector<std::string>{"one", "two", "three"});
    REQUIRE(r.memory->anchors == std::vector<core::MessageId>{2, 3, 1});
    REQUIRE(r.telemetry->rerank_ok.load() == 1);
    REQUIRE(r.telemetry->rerank_errors.load() == 0);
    REQUIRE(r.telemetry->rerank_latencies.load() == 1);
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4);
    REQUIRE(r.llm->last_messages.at(1).content.contains("one"));
    REQUIRE(r.llm->last_messages.at(1).content.find("one") < r.llm->last_messages.at(1).content.find("two"));
    const auto line = logs.line_containing(spdlog::level::debug, "brain: recall");
    REQUIRE_FALSE(line.contains("0.9"));
    REQUIRE_FALSE(line.contains("0.5"));
    REQUIRE_FALSE(line.contains("scores="));
}

/* Equal rerank scores fall back to the search's cosine order and then the message id, so the reranker cannot turn a
   tie into an arbitrary order. */
TEST_CASE("brain: rerank ties keep the cosine order and message id", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.rerank_enabled = true;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(2, "second", core::MessageDirection::incoming), 0.8F});
    r.memory->hits.push_back({stored(1, "first", core::MessageDirection::incoming), 0.9F});
    r.memory->hits.push_back({stored(3, "third", core::MessageDirection::incoming), 0.7F});
    r.llm->rerank_scores = {0.5F, 0.5F, 0.0F};
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    /* The input order is 2, 1, 3; the tied 1 and 2 keep cosine order, which puts 1 before 2. */
    REQUIRE(r.memory->anchors == std::vector<core::MessageId>{1, 2, 3});
}

/* A failed rerank is fail-open: the cosine order stands, one Warn names the code and no query or candidate text
   reaches the log. */
TEST_CASE("brain: a failed rerank keeps cosine order", "[brain][llm][RULE-MEMORY-05]") {
    btesting::LogCapture logs;
    Rig r;
    r.rerank_enabled = true;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(1, "first", core::MessageDirection::incoming), 0.9F});
    r.memory->hits.push_back({stored(2, "second", core::MessageDirection::incoming), 0.8F});
    r.llm->rerank_fail_with = core::ErrorCode::llm_timeout;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->anchors == std::vector<core::MessageId>{1, 2});
    REQUIRE(r.telemetry->rerank_errors.load() == 1);
    REQUIRE(r.telemetry->rerank_ok.load() == 0);
    REQUIRE(r.telemetry->rerank_latencies.load() == 1);
    const auto line = logs.line_containing(spdlog::level::warn, "brain: recall rerank failed");
    REQUIRE(line.contains("code=llm_timeout"));
    REQUIRE(line.contains("keeping cosine order"));
    REQUIRE_FALSE(line.contains("first"));
    REQUIRE_FALSE(line.contains("second"));
}

/* The documented off switch is the empty endpoint: no rerank call and no failure, but the disabled series says why
   cosine order is the one the prompt sees. */
TEST_CASE("brain: a disabled recall rerank keeps cosine order", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(1, "first", core::MessageDirection::incoming), 0.9F});
    r.memory->hits.push_back({stored(2, "second", core::MessageDirection::incoming), 0.8F});
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->anchors == std::vector<core::MessageId>{1, 2});
    REQUIRE(r.llm->rerank_calls.load() == 0);
    REQUIRE(r.telemetry->rerank_disabled.load() == 1);
    REQUIRE(r.telemetry->rerank_errors.load() == 0);
    REQUIRE(r.telemetry->rerank_latencies.load() == 0);
}

/* Fewer than two candidates is already an order: one hit is not worth a request, and no latency is observed. */
TEST_CASE("brain: a single recall hit is not reranked", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.rerank_enabled = true;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(1, "only", core::MessageDirection::incoming), 0.9F});
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->anchors == std::vector<core::MessageId>{1});
    REQUIRE(r.llm->rerank_calls.load() == 0);
    REQUIRE(r.telemetry->rerank_ok.load() == 0);
    REQUIRE(r.telemetry->rerank_disabled.load() == 1);
    REQUIRE(r.telemetry->rerank_errors.load() == 0);
    REQUIRE(r.telemetry->rerank_latencies.load() == 0);
}
} // namespace aw::smlq_sfw::brain
