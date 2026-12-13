/** @file test_attitude_engine.cpp A contact's standing in code: the label the two numbers derive, the caps one
    exchange meets, the parser's whole-answer rule and the engine's baseline, write and unusable row */

#include "brain/attitude.hpp"

#include "attitude_fixture.hpp"
#include "testing.hpp"

#include "core/trace_id.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace btesting = aw::smlq_sfw::brain::testing;

namespace aw::smlq_sfw::brain {
namespace {

constexpr core::ChatId kChat = 77;
constexpr std::size_t kStranger = static_cast<std::size_t>(core::AttitudeLabel::stranger);

std::string attitude_json(double closeness, double trust) {
    return nlohmann::json{{"closeness_delta", closeness}, {"trust_delta", trust}}.dump();
}

} // namespace

/* The label is code, and the two thresholds of its two numbers are the whole of it: he is a stranger until she knows
   him at all, and only then does trust's band decide. */
TEST_CASE("brain: a contact's label is derived from closeness and trust", "[brain][attitude]") {
    using core::AttitudeLabel;
    REQUIRE(AttitudeState{}.label() == AttitudeLabel::stranger);
    REQUIRE(AttitudeState{.closeness = 0.19, .trust = 0.9}.label() == AttitudeLabel::stranger);
    REQUIRE(AttitudeState{.closeness = 0.2, .trust = 0.0}.label() == AttitudeLabel::neutral);
    REQUIRE(AttitudeState{.closeness = 0.2, .trust = 0.19}.label() == AttitudeLabel::neutral);
    REQUIRE(AttitudeState{.closeness = 0.2, .trust = 0.2}.label() == AttitudeLabel::friendly);
    REQUIRE(AttitudeState{.closeness = 0.2, .trust = -0.2}.label() == AttitudeLabel::hostile);
    REQUIRE(AttitudeState{.closeness = 0.69, .trust = 0.9}.label() == AttitudeLabel::friendly);
    REQUIRE(AttitudeState{.closeness = 0.7, .trust = 0.2}.label() == AttitudeLabel::close);
    REQUIRE(AttitudeState{.closeness = 0.7, .trust = 0.19}.label() == AttitudeLabel::neutral);
    REQUIRE(AttitudeState{.closeness = 1.0, .trust = -1.0}.label() == AttitudeLabel::hostile);
}

/* The engine decides what a proposal buys: closeness never falls and rises by at most 0.15 an exchange, trust rises by
   at most 0.1 and falls by at most 0.3 — so a proposal of +1, all a successful injection could buy, is a tenth of
   trust — and thirty days of quiet return trust to zero while closeness stays. */
TEST_CASE("brain: one exchange is capped and no signal leaves the bounds", "[brain][attitude]") {
    const auto none = std::chrono::milliseconds{0};
    const auto exchanged = next_attitude(AttitudeState{}, AttitudeSignal{.closeness = 1.0, .trust = 1.0}, none);
    REQUIRE(exchanged.closeness == Catch::Approx(0.15));
    REQUIRE(exchanged.trust == Catch::Approx(0.1));

    const auto rude = next_attitude(AttitudeState{}, AttitudeSignal{.closeness = 0.05, .trust = -1.0}, none);
    REQUIRE(rude.closeness == Catch::Approx(0.05));
    REQUIRE(rude.trust == Catch::Approx(-0.3));

    /* Clamped at both ends: a standing already there cannot move further out, whatever the signal asks. */
    const auto top = next_attitude(AttitudeState{.closeness = 1.0, .trust = 1.0},
                                   AttitudeSignal{.closeness = 1.0, .trust = 1.0}, none);
    REQUIRE(top.closeness == 1.0);
    REQUIRE(top.trust == 1.0);
    const auto bottom = next_attitude(AttitudeState{.closeness = 0.0, .trust = -1.0},
                                      AttitudeSignal{.closeness = 1.0, .trust = -1.0}, none);
    REQUIRE(bottom.closeness == Catch::Approx(0.15));
    REQUIRE(bottom.trust == -1.0);

    /* Quiet relaxes trust and only trust: half the window halves the gap, the whole window closes it. */
    const auto half =
        next_attitude(AttitudeState{.closeness = 0.5, .trust = 0.5}, AttitudeSignal{}, std::chrono::hours{24 * 15});
    REQUIRE(half.closeness == 0.5);
    REQUIRE(half.trust == Catch::Approx(0.25));
    const auto quiet =
        next_attitude(AttitudeState{.closeness = 0.5, .trust = -0.8}, AttitudeSignal{}, std::chrono::hours{24 * 30});
    REQUIRE(quiet.closeness == 0.5);
    REQUIRE(quiet.trust == Catch::Approx(0.0));
    /* A clock that moved back is no step at all. */
    const auto back = next_attitude(AttitudeState{.closeness = 0.5, .trust = 0.5}, AttitudeSignal{},
                                    std::chrono::milliseconds{-1000});
    REQUIRE(back.closeness == 0.5);
    REQUIRE(back.trust == 0.5);
}

/* A proposal is a whole answer: two numbers inside their own ranges, or the answer goes with its reason. */
TEST_CASE("brain: an attitude proposal is a whole answer or none", "[brain][attitude]") {
    const auto good = parse_attitude_delta(R"({"closeness_delta": 0.5, "trust_delta": -0.25})");
    REQUIRE(good);
    REQUIRE(good->closeness == 0.5);
    REQUIRE(good->trust == -0.25);

    const auto refused = [](std::string_view answer) { return !parse_attitude_delta(answer); };
    REQUIRE(refused("not json at all"));
    REQUIRE(refused(R"([{"closeness_delta": 0.1, "trust_delta": 0.1}])"));
    /* One key short, one key too many. */
    REQUIRE(refused(R"({"closeness_delta": 0.1})"));
    REQUIRE(refused(R"({"closeness_delta": 0.1, "trust_delta": 0.1, "label": "close"})"));
    /* A string where a number belongs, and either range, both ways. */
    REQUIRE(refused(R"({"closeness_delta": "0.1", "trust_delta": 0.1})"));
    REQUIRE(refused(attitude_json(-0.1, 0.0)));
    REQUIRE(refused(attitude_json(1.1, 0.0)));
    REQUIRE(refused(attitude_json(0.5, 1.1)));
    REQUIRE(refused(attitude_json(0.5, -1.1)));
}

/* The engine owns the row: a chat with none answers the baseline, one update writes the capped move, and a row this
   build cannot use is one Warn and the baseline again. */
TEST_CASE("brain: the engine answers a stranger and writes the capped move", "[brain][attitude]") {
    auto store = std::make_shared<btesting::AttitudeStore>();
    auto telemetry = std::make_shared<btesting::RecordingTelemetry>();
    btesting::LogCapture logs;
    auto engine = create_attitude_engine(store, telemetry, [] { return core::Timestamp{}; });

    const auto baseline = engine->state(core::SequentialTraceIdSource::for_index(1), kChat).result();
    REQUIRE(baseline.label() == core::AttitudeLabel::stranger);
    REQUIRE(store->writes == 0);

    const auto updated =
        engine
            ->update(core::SequentialTraceIdSource::for_index(2), kChat, AttitudeSignal{.closeness = 1.0, .trust = 1.0})
            .result();
    REQUIRE(updated);
    REQUIRE(updated->closeness == Catch::Approx(0.15));
    REQUIRE(updated->trust == Catch::Approx(0.1));
    REQUIRE(telemetry->attitude_updates.at(kStranger).load() == 1);
    REQUIRE(store->writes == 1);
    REQUIRE(store->row.has_value());
    const auto stored = store->row.value_or(core::AttitudeRecord{});
    REQUIRE(stored.chat_id == kChat);
    REQUIRE(stored.closeness == Catch::Approx(0.15));
    REQUIRE(stored.trust == Catch::Approx(0.1));

    /* A row outside a bound is not a standing: one Warn with the code, and the answer is the baseline. */
    store->row =
        core::AttitudeRecord{.chat_id = kChat, .closeness = 1.5, .trust = 0.0, .updated_at = core::Timestamp{}};
    const auto unusable = engine->state(core::SequentialTraceIdSource::for_index(3), kChat).result();
    REQUIRE(unusable.label() == core::AttitudeLabel::stranger);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "attitude_state_invalid").empty());
}

} // namespace aw::smlq_sfw::brain
