/** @file metrics_management.cpp The management path's families — each operation by its bounded label and outcome, the
    operation's own time, and the counters with no label: the owner check's refusals, the flood waits honoured and the
    confirmations that lapsed unused — built into the registry metrics.cpp creates */

/* Split from metrics.cpp by the 500-line ceiling, as metrics_tools.cpp, metrics_image.cpp and metrics_web.cpp were:
   the families one feature reports are one responsibility, apart from the exposer and from the calls a domain
   makes. */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <prometheus/counter.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <cstddef>
#include <vector>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_management_families(Impl& impl) {
    /* Every operation the contract names, by every answer the gate gives, split into the three families the path has:
       the account's own operations, a chat's messages and the Groups phase's five. A target's id and a command's
       arguments are never a label, and the series exist before the first owner command. */
    auto& ops =
        prometheus::BuildCounter()
            .Name("management_ops_total")
            .Help("The account's own management operations by operation and outcome: applied, refused, denied or "
                  "failed")
            .Register(*impl.registry);
    auto& messages = prometheus::BuildCounter()
                         .Name("message_ops_total")
                         .Help("Message operations by operation and outcome: applied, refused, denied or failed")
                         .Register(*impl.registry);
    auto& groups = prometheus::BuildCounter()
                       .Name("group_ops_total")
                       .Help("Group operations by operation and outcome — the account's memberships and a member's "
                             "status: applied, refused, denied or failed")
                       .Register(*impl.registry);
    for (const auto op : core::kManagementOps) {
        const auto index = static_cast<std::size_t>(op);
        if (core::is_message_op(op)) {
            for (const auto status : kManagementStatuses) {
                impl.message_ops.at(index).at(static_cast<std::size_t>(status)) =
                    &messages.Add({{"op", label(op)}, {"status", label(status)}});
            }
            continue;
        }
        if (core::is_group_op(op)) {
            for (const auto status : kManagementStatuses) {
                impl.group_ops.at(index).at(static_cast<std::size_t>(status)) =
                    &groups.Add({{"op", label(op)}, {"status", label(status)}});
            }
            continue;
        }
        for (const auto status : kManagementStatuses) {
            impl.management_ops.at(index).at(static_cast<std::size_t>(status)) =
                &ops.Add({{"op", label(op)}, {"status", label(status)}});
        }
    }

    /* The operation's own time: one TDLib request with the channel's deadline, so the tool call's range is this
       one's too, and a message operation's time is measured by the same histogram. A refused, denied or replayed call
       reports nothing here. */
    auto& latency = prometheus::BuildHistogram()
                        .Name("management_latency_seconds")
                        .Help("Time of one management operation, from the audit claim to its answer")
                        .Register(*impl.registry);
    for (const auto op : core::kManagementOps) {
        impl.management_latency.at(static_cast<std::size_t>(op)) =
            &latency.Add({{"op", label(op)}}, std::vector<double>(kToolCallBuckets.begin(), kToolCallBuckets.end()));
    }

    /* The bytes one group of operations moves: a file transfer's own counter, by its direction and never by the file.
       A refused or failed transfer adds nothing, so the two series answer "how much went over the wire" and nothing
       about what it was. */
    auto& transfer = prometheus::BuildCounter()
                         .Name("media_transfer_bytes")
                         .Help("Bytes a management file transfer moved, by direction: a file uploaded or downloaded")
                         .Register(*impl.registry);
    for (const auto direction : kMediaTransferDirections) {
        impl.media_transfers.at(static_cast<std::size_t>(direction)) = &transfer.Add({{"direction", label(direction)}});
    }

    /* The membership changes the four applied: one count with no label, beside the per-operation family, so a dashboard
       answers "how often did the account join or leave" in one series. A refused or denied call moves nothing. */
    auto& changes = prometheus::BuildCounter()
                        .Name("group_membership_changes_total")
                        .Help("Membership changes the account applied: a join, a leave, or a group or channel it "
                              "created")
                        .Register(*impl.registry);
    impl.group_membership_changes = &changes.Add({});

    /* The four label-free counters: how often the path refused for want of permission, how often the server made the
       channel wait, how often a confirmation lapsed unused, and how many membership changes applied. None carries an id,
       a text or a delay — the count is the whole statement. */
    auto& denied = prometheus::BuildCounter()
                       .Name("permission_denied_total")
                       .Help("Management calls refused for want of permission: the sender was not the owner, or the "
                             "moderation path had no standing")
                       .Register(*impl.registry);
    impl.permission_denied = &denied.Add({});
    auto& waits = prometheus::BuildCounter()
                      .Name("flood_wait_total")
                      .Help("TDLib flood waits the channel honoured: the server named a delay and no request was sent "
                            "again before it ended")
                      .Register(*impl.registry);
    impl.flood_wait = &waits.Add({});
    auto& lapsed = prometheus::BuildCounter()
                       .Name("confirmation_expiry_total")
                       .Help("Confirmation nonces that lapsed unused and were swept when the next confirmation opened")
                       .Register(*impl.registry);
    impl.confirmation_expiry = &lapsed.Add({});
}

} // namespace aw::smlq_sfw::telemetry
