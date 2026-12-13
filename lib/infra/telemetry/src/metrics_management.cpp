/** @file metrics_management.cpp The management path's four families — one operation by its bounded label and outcome,
    the operation's own time, the owner check's refusals and the flood waits honoured — built into the registry
    metrics.cpp creates */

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
    /* Every operation the contract names, by every answer the gate gives: a target's id and a command's arguments are
       never a label, and the series exist before the first owner command. */
    auto& ops = prometheus::BuildCounter()
                    .Name("management_ops_total")
                    .Help("Management operations by operation and outcome: applied, refused, denied or failed")
                    .Register(*impl.registry);
    for (const auto op : kManagementOps) {
        for (const auto status : kManagementStatuses) {
            impl.management_ops.at(static_cast<std::size_t>(op)).at(static_cast<std::size_t>(status)) =
                &ops.Add({{"op", label(op)}, {"status", label(status)}});
        }
    }

    /* The operation's own time: one TDLib request with the channel's deadline, so the tool call's range is this
       one's too. A refused, denied or replayed call reports nothing here. */
    auto& latency = prometheus::BuildHistogram()
                        .Name("management_latency_seconds")
                        .Help("Time of one management operation, from the audit claim to its answer")
                        .Register(*impl.registry);
    for (const auto op : kManagementOps) {
        impl.management_latency.at(static_cast<std::size_t>(op)) =
            &latency.Add({{"op", label(op)}}, std::vector<double>(kToolCallBuckets.begin(), kToolCallBuckets.end()));
    }

    /* The two label-free counters: how often somebody but the owner tried, and how often the server made the channel
       wait. Neither carries an id, a text or a delay — the count is the whole statement. */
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
}

} // namespace aw::smlq_sfw::telemetry
