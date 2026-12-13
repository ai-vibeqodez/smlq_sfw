/** @file metrics_management_test.cpp The management path's four families on their own: every series at zero before an
    owner commands anything, the operation's counter and time, and the two label-free counters a denial and a flood
    wait move */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("telemetry: the management families exist at zero and follow their calls", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    SECTION("every operation and answer has its series before the first owner command") {
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(management_ops_total{op="add_contact",status="applied"} 0)"));
        REQUIRE(has(text, R"(management_ops_total{op="delete_contacts",status="refused"} 0)"));
        REQUIRE(has(text, R"(management_ops_total{op="import_contacts",status="denied"} 0)"));
        REQUIRE(has(text, R"(management_ops_total{op="set_profile_photo",status="failed"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="block"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="set_bio"} 0)"));
        REQUIRE(has(text, "permission_denied_total 0\n"));
        REQUIRE(has(text, "flood_wait_total 0\n"));
    }

    /* The operation's own series and time, and the two counters no operation moves — a sender that was not the owner,
       and a server flood wait the channel honoured. */
    SECTION("an operation moves its counter and its time, and a denial and a flood wait their own") {
        telemetry.management_op(core::ManagementOp::add_contact, core::ManagementStatus::applied);
        telemetry.management_op(core::ManagementOp::delete_contacts, core::ManagementStatus::refused);
        telemetry.management_op(core::ManagementOp::delete_contacts, core::ManagementStatus::refused);
        telemetry.observe_management_op(core::ManagementOp::add_contact, std::chrono::milliseconds(30));
        telemetry.permission_denied();
        telemetry.flood_wait();
        telemetry.flood_wait();
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(management_ops_total{op="add_contact",status="applied"} 1)"));
        REQUIRE(has(text, R"(management_ops_total{op="delete_contacts",status="refused"} 2)"));
        REQUIRE(has(text, R"(management_ops_total{op="delete_contacts",status="applied"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="add_contact"} 1)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="delete_contacts"} 0)"));
        REQUIRE(has(text, "permission_denied_total 1\n"));
        REQUIRE(has(text, "flood_wait_total 2\n"));
    }
}
