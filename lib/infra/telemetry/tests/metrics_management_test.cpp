/** @file metrics_management_test.cpp The management path's families on their own: every series at zero before an owner
    commands anything, the two operation counters and the shared time, and the label-free counters a denial, a flood wait
    and a lapsed confirmation move */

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
        /* The message operations are the second family: their own series, and the shared latency covers them too. */
        REQUIRE(has(text, R"(message_ops_total{op="delete_messages",status="refused"} 0)"));
        REQUIRE(has(text, R"(message_ops_total{op="pin_message",status="applied"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="forward_messages"} 0)"));
        /* The two transfers are the account's own operations, and their bytes are one counter per direction. */
        REQUIRE(has(text, R"(management_ops_total{op="upload_media",status="applied"} 0)"));
        REQUIRE(has(text, R"(management_ops_total{op="download_media",status="failed"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="upload_media"} 0)"));
        REQUIRE(has(text, R"(media_transfer_bytes{direction="upload"} 0)"));
        REQUIRE(has(text, R"(media_transfer_bytes{direction="download"} 0)"));
        /* The Groups phase's four are the third family: their own series, and the shared latency covers them too. */
        REQUIRE(has(text, R"(group_ops_total{op="join_chat",status="applied"} 0)"));
        REQUIRE(has(text, R"(group_ops_total{op="leave_chat",status="refused"} 0)"));
        REQUIRE(has(text, R"(group_ops_total{op="create_basic_group_chat",status="denied"} 0)"));
        REQUIRE(has(text, R"(group_ops_total{op="create_supergroup_chat",status="failed"} 0)"));
        REQUIRE(has(text, R"(group_ops_total{op="set_chat_member_status",status="refused"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="join_chat"} 0)"));
        /* Nothing of the membership family is counted as the account's own operation or as a message. */
        REQUIRE_FALSE(has(text, R"(management_ops_total{op="join_chat")"));
        REQUIRE_FALSE(has(text, R"(message_ops_total{op="join_chat")"));
        REQUIRE(has(text, "group_membership_changes_total 0\n"));
        REQUIRE(has(text, "permission_denied_total 0\n"));
        REQUIRE(has(text, "flood_wait_total 0\n"));
        REQUIRE(has(text, "confirmation_expiry_total 0\n"));
    }

    /* The operation's own series and time, and the two counters no operation moves — a sender that was not the owner,
       and a server flood wait the channel honoured. */
    SECTION("an operation moves its counter and its time, and a denial and a flood wait their own") {
        telemetry.management_op(core::ManagementOp::add_contact, core::ManagementStatus::applied);
        telemetry.management_op(core::ManagementOp::delete_contacts, core::ManagementStatus::refused);
        telemetry.management_op(core::ManagementOp::delete_contacts, core::ManagementStatus::refused);
        telemetry.observe_management_op(core::ManagementOp::add_contact, std::chrono::milliseconds(30));
        telemetry.management_op(core::ManagementOp::delete_messages, core::ManagementStatus::refused);
        telemetry.observe_management_op(core::ManagementOp::delete_messages, std::chrono::milliseconds(20));
        telemetry.permission_denied();
        telemetry.flood_wait();
        telemetry.flood_wait();
        telemetry.confirmation_expired(2);
        telemetry.media_transfer(core::MediaTransferDirection::upload, 40);
        telemetry.media_transfer(core::MediaTransferDirection::download, 12);
        telemetry.media_transfer(core::MediaTransferDirection::download, 8);
        telemetry.management_op(core::ManagementOp::join_chat, core::ManagementStatus::applied);
        telemetry.observe_management_op(core::ManagementOp::join_chat, std::chrono::milliseconds(10));
        telemetry.group_membership_change();
        telemetry.group_membership_change();
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(management_ops_total{op="add_contact",status="applied"} 1)"));
        REQUIRE(has(text, R"(management_ops_total{op="delete_contacts",status="refused"} 2)"));
        REQUIRE(has(text, R"(management_ops_total{op="delete_contacts",status="applied"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="add_contact"} 1)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="delete_contacts"} 0)"));
        REQUIRE(has(text, R"(message_ops_total{op="delete_messages",status="refused"} 1)"));
        /* One family per operation: a message operation moves no series of the account's own. */
        REQUIRE_FALSE(has(text, R"(management_ops_total{op="delete_messages",status="refused"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="delete_messages"} 1)"));
        REQUIRE(has(text, "permission_denied_total 1\n"));
        REQUIRE(has(text, "flood_wait_total 2\n"));
        REQUIRE(has(text, "confirmation_expiry_total 2\n"));
        /* The bytes, by direction: the counter's value and never a label. */
        REQUIRE(has(text, R"(media_transfer_bytes{direction="upload"} 40)"));
        REQUIRE(has(text, R"(media_transfer_bytes{direction="download"} 20)"));
        /* A membership operation moves its family, the shared time, and the label-free count of the changes applied. */
        REQUIRE(has(text, R"(group_ops_total{op="join_chat",status="applied"} 1)"));
        REQUIRE(has(text, R"(group_ops_total{op="join_chat",status="refused"} 0)"));
        REQUIRE(has(text, R"(management_latency_seconds_count{op="join_chat"} 1)"));
        REQUIRE(has(text, "group_membership_changes_total 2\n"));
    }
}
