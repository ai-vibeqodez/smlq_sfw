/** @file metrics_standing_test.cpp A contact's standing as one metric family: every label and every outcome at zero
    before the first contact writes, the counters moving by the label and the outcome, and no chat or user id in a label */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("telemetry: the standing's family follows the label and the outcome", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    /* Every label the engine can derive and every outcome a proposal can end in has its series before the first
       contact writes, so a dashboard does not come alive one standing at a time. */
    const auto zero = telemetry.render();
    for (const auto* label : {"stranger", "neutral", "friendly", "close", "hostile"}) {
        REQUIRE(has(zero, std::string{R"(attitude_updates_total{label=")"} + label + R"("} 0)"));
    }
    for (const auto* outcome : {"applied", "unanswered", "invalid", "unstored", "cancelled"}) {
        REQUIRE(has(zero, std::string{R"(attitude_proposals_total{outcome=")"} + outcome + R"("} 0)"));
    }

    /* One increment per move and per outcome, by the bounded label — never the chat, the exchange or a word. */
    telemetry.attitude_update(core::AttitudeLabel::friendly);
    telemetry.attitude_update(core::AttitudeLabel::hostile);
    telemetry.attitude_update(core::AttitudeLabel::hostile);
    telemetry.attitude_proposal(core::AttitudeProposal::applied);
    telemetry.attitude_proposal(core::AttitudeProposal::invalid);
    const auto text = telemetry.render();
    REQUIRE(has(text, R"(attitude_updates_total{label="stranger"} 0)"));
    REQUIRE(has(text, R"(attitude_updates_total{label="friendly"} 1)"));
    REQUIRE(has(text, R"(attitude_updates_total{label="hostile"} 2)"));
    REQUIRE(has(text, R"(attitude_proposals_total{outcome="applied"} 1)"));
    REQUIRE(has(text, R"(attitude_proposals_total{outcome="invalid"} 1)"));
    REQUIRE(has(text, R"(attitude_proposals_total{outcome="unstored"} 0)"));
}
