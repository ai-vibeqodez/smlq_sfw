/** @file job_gate_test.cpp The gate's two caps: one job runs at a time, four start inside the hour, and a request past
    either waits — only its deadline or a shutdown ends the wait — counted in the queue's depth */

#include "job_gate.hpp"

#include "comfy_fake.hpp"

#include <catch2/catch_test_macros.hpp>

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>

#include <chrono>
#include <expected>
#include <memory>
#include <string>
#include <utility>

namespace aw::smlq_sfw::infra::comfy {

namespace {

using testing::brief_sleep;
using testing::DepthProbe;
using testing::ends_cancelled;
using testing::no_sleep;
using testing::StepClock;
using testing::wait_until;

using TimePoint = std::chrono::steady_clock::time_point;

/* A gate whose clock stands still unless a case says otherwise: only its caps end a wait here, never time. */
struct GateRig {
    std::shared_ptr<DepthProbe> telemetry = std::make_shared<DepthProbe>();
    std::shared_ptr<StepClock> clock;
    JobGate gate;

    explicit GateRig(std::chrono::milliseconds step = std::chrono::milliseconds{0}, sleep_fn sleep = brief_sleep)
        : clock(std::make_shared<StepClock>(step)),
          gate(telemetry, [clock = clock] { return (*clock)(); }, std::move(sleep)) {}

    [[nodiscard]] static TimePoint far() { return TimePoint{} + std::chrono::hours{2}; }
};

constexpr std::chrono::seconds kHour{3600};

} // namespace

/* Pins docs/LLM.md § Drawing: the image generator, "one active job per chat, four jobs per hour" as RULE-RATE-10
   states them; the literals, so the document and the caps change together. */
TEST_CASE("comfy: the job caps are the documented numbers", "[comfy][RULE-RATE-10]") {
    STATIC_REQUIRE(kJobsPerHour == 4);
    STATIC_REQUIRE(kJobsPerHourWindow == std::chrono::minutes{60});
}

TEST_CASE("comfy: one job runs at a time and a second waits for the first to be done", "[comfy][RULE-RATE-10]") {
    GateRig rig;
    auto first = rig.gate.acquire(7, GateRig::far(), "0000000000000001", {}).result();
    REQUIRE(first);

    /* The second request is queued behind the first, and nothing but the first's end admits it. */
    auto second = rig.gate.acquire(7, GateRig::far(), "0000000000000002", {});
    wait_until([&] { return rig.telemetry->depth.load() == 1; });
    REQUIRE_FALSE(second.await_ready());

    /* The first job is done: its lease dies with the value that held it. */
    first = std::unexpected(core::Error{core::ErrorCode::success, "done"});
    wait_until([&] { return rig.telemetry->depth.load() == 0; });
    auto held = second.result();
    REQUIRE(held);
}

TEST_CASE("comfy: four jobs start inside the hour and the fifth waits for the window", "[comfy][RULE-RATE-10]") {
    /* A clock that moves a second per question, and a sleeper that does not sleep: the wait is asked forward in
       time until the oldest of the four is an hour old. */
    GateRig rig{std::chrono::milliseconds{1000}, no_sleep};
    for (int job = 1; job <= 4; ++job) {
        auto lease = rig.gate.acquire(7, GateRig::far(), "0000000000000001", {}).result();
        REQUIRE(lease);
    }
    const auto before = (*rig.clock)();
    auto fifth = rig.gate.acquire(8, GateRig::far(), "0000000000000002", {}).result();
    REQUIRE(fifth);
    const auto after = (*rig.clock)();
    /* The first job started at the clock's first second: the window frees its place an hour later, a few reads
       before the hour mark on this clock. */
    CHECK(after - before >= kHour - std::chrono::seconds{5});
    CHECK(after - before < kHour);
}

TEST_CASE("comfy: a request that gets no turn by its deadline is a timeout and leaves the queue",
          "[comfy][RULE-RATE-10]") {
    GateRig rig{std::chrono::milliseconds{1000}, no_sleep};
    auto held = rig.gate.acquire(7, GateRig::far(), "0000000000000001", {}).result();
    REQUIRE(held);
    const auto started = (*rig.clock)();
    auto refused = rig.gate.acquire(8, started + std::chrono::minutes{10}, "0000000000000002", {}).result();
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == core::ErrorCode::external_timeout);
    CHECK(refused.error().trace_id == "0000000000000002");
    CHECK(rig.telemetry->depth.load() == 0);
    /* The slot is still the first job's. */
    CHECK_FALSE(rig.gate.acquire(8, started + std::chrono::minutes{10}, "0000000000000003", {}).result().has_value());
}

TEST_CASE("comfy: a waiting request cancelled at shutdown throws and leaves the queue", "[comfy]") {
    GateRig rig;
    auto held = rig.gate.acquire(7, GateRig::far(), "0000000000000001", {}).result();
    REQUIRE(held);
    aw::tpl::threading::CancellationTokenSource source;
    auto waiting = rig.gate.acquire(7, GateRig::far(), "0000000000000002", source.token());
    wait_until([&] { return rig.telemetry->depth.load() == 1; });
    source.cancel();
    REQUIRE(ends_cancelled(waiting));
    CHECK(rig.telemetry->depth.load() == 0);
}

} // namespace aw::smlq_sfw::infra::comfy
