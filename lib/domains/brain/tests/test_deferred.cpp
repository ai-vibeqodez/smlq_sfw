/** @file test_deferred.cpp The sleep gate: a sleeping burst is stored and nothing is shown or generated, and a schedule
    that cannot be made answers the message now */

#include "deferred_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace dfix = aw::smlq_sfw::brain::testing::deferred;
namespace btesting = aw::smlq_sfw::brain::testing;
namespace brain = aw::smlq_sfw::brain;
namespace events = aw::smlq_sfw::core::events;
namespace core = aw::smlq_sfw::core;

using dfix::kChat;
using dfix::kMorningDay;
using dfix::kNightDay;
using dfix::kSender;
using dfix::message;
using dfix::Rig;
using dfix::ts;

TEST_CASE("brain: a sleeping burst schedules and sends nothing", "[brain][deferred][RULE-BRAIN-05][E2E-BRAIN-11]") {
    Rig r;
    btesting::LogCapture log;
    const auto night = btesting::utc_at(kNightDay, 23, 30);
    auto presence = core::PresenceConfig{};
    presence.defer_replies = true;
    auto pipeline = r.make_pipeline(presence, night);

    const auto trace = core::SequentialTraceIdSource::for_index(1);
    brain::TurnInput input{trace,
                           kChat,
                           2,
                           events::TurnTrigger::inbound,
                           {message(1, "привет", btesting::utc_at(kNightDay, 23, 29)),
                            message(2, "как дела", btesting::utc_at(kNightDay, 23, 30))}};
    REQUIRE(r.run(pipeline, input) == nullptr);

    REQUIRE(r.sent() == 0);
    REQUIRE(r.typed() == 0);
    REQUIRE(r.model->calls.load() == 0);
    {
        std::scoped_lock lock(r.deferred->mu);
        REQUIRE(r.deferred->saved.size() == 2);
        const auto& first = r.deferred->saved.at(0);
        REQUIRE(first.chat_id == kChat);
        REQUIRE(first.message_id == 1);
        REQUIRE(first.sender_user_id == kSender);
        REQUIRE(first.trace_id == trace);
        REQUIRE(first.text == "привет");
        REQUIRE(first.received_at == ts(btesting::utc_at(kNightDay, 23, 29)));
        /* Both rows of the burst are due at the same instant: the morning the window ends. */
        REQUIRE(first.due_at == ts(btesting::utc_at(kMorningDay, 8, 0)));
        REQUIRE(first.created_at == ts(night));
        REQUIRE(r.deferred->saved.at(1).due_at == first.due_at);
    }
    REQUIRE(r.telemetry->deferred_statuses.at(static_cast<std::size_t>(core::DeferredStatus::scheduled)).load() == 2);
    REQUIRE(r.telemetry->deferred_statuses.at(static_cast<std::size_t>(core::DeferredStatus::failed)).load() == 0);
    /* The line names the trace, the chat and the due time, and never the message. */
    const auto line = log.line_containing(spdlog::level::info, "deferred: scheduled");
    REQUIRE(!line.empty());
    REQUIRE(line.contains(trace));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
    REQUIRE(line.contains("due_at=1768550400"));
    REQUIRE_FALSE(line.contains("привет"));
}

/* The queue may only change when a reply is written, never whether: a store that refuses the rows, a zone that names no
   due time and the switch being off all answer the message now. */

TEST_CASE("brain: a schedule that cannot be made answers the message now",
          "[brain][deferred][RULE-BRAIN-05][E2E-BRAIN-13]") {
    Rig r;
    btesting::LogCapture log;
    const auto night = btesting::utc_at(kNightDay, 23, 30);
    auto presence = core::PresenceConfig{};
    presence.defer_replies = true;
    const auto burst =
        brain::TurnInput{core::SequentialTraceIdSource::for_index(1),
                         kChat,
                         2,
                         events::TurnTrigger::inbound,
                         {message(1, "привет", btesting::utc_at(kNightDay, 23, 29)), message(2, "как дела", night)}};

    SECTION("a store error is one Warn and the reply goes out") {
        r.deferred->save_failure = core::ErrorCode::deferred_turn_store_failed;
        auto pipeline = r.make_pipeline(presence, night);
        REQUIRE(r.run(pipeline, burst) == nullptr);
        REQUIRE(r.sent() == 1);
        /* The reply, the mood proposal and the contact's standing proposal that follow it: the normal reply path,
           with nothing skipped for the gate. */
        REQUIRE(r.model->calls.load() == 3);
        REQUIRE(r.telemetry->deferred_statuses.at(static_cast<std::size_t>(core::DeferredStatus::failed)).load() == 1);
        REQUIRE(r.telemetry->deferred_statuses.at(static_cast<std::size_t>(core::DeferredStatus::scheduled)).load() ==
                0);
        REQUIRE(!log.line_containing(spdlog::level::warn, "deferred: schedule failed").empty());
    }
    SECTION("presence.defer_replies off is the reply path as it was") {
        auto off = core::PresenceConfig{};
        auto pipeline = r.make_pipeline(off, night);
        REQUIRE(r.run(pipeline, burst) == nullptr);
        REQUIRE(r.sent() == 1);
        std::scoped_lock lock(r.deferred->mu);
        REQUIRE(r.deferred->saved.empty());
    }
    SECTION("a due time the calendar cannot name answers now") {
        auto pipeline = r.make_pipeline(
            presence, night,
            [](std::chrono::system_clock::time_point) -> std::optional<core::Timestamp> { return std::nullopt; });
        REQUIRE(r.run(pipeline, burst) == nullptr);
        REQUIRE(r.sent() == 1);
        REQUIRE(r.telemetry->deferred_statuses.at(static_cast<std::size_t>(core::DeferredStatus::failed)).load() == 1);
        REQUIRE(!log.line_containing(spdlog::level::warn, "deferred: no quiet-window end").empty());
    }
}

/* The tick resumes a row a previous process left behind: one turn with the stored message as its burst, a fresh trace,
   the row gone, and a second tick that publishes nothing. */
