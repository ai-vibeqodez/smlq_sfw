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
    /* Every operation the contract names, by every answer the gate gives, split into the two families the path has: the
       account's own operations and a chat's messages. A target's id and a command's arguments are never a label, and the
       series exist before the first owner command. */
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
    for (const auto op : kOperations) {
        const auto index = static_cast<std::size_t>(op);
        if (core::is_message_op(op)) {
            for (const auto status : kManagementStatuses) {
                impl.message_ops.at(index).at(static_cast<std::size_t>(status)) =
                    &messages.Add({{"op", label(op)}, {"status", label(status)}});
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
    for (const auto op : kOperations) {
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

    /* The three label-free counters: how often somebody but the owner tried, how often the server made the channel
       wait, and how often a confirmation lapsed unused. Neither carries an id, a text or a delay — the count is the
       whole statement. */
    auto& denied = prometheus::BuildCounter()
                       .Name("permission_denied_total")
                       .Help("Management calls refused because the sender was not the owner")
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
