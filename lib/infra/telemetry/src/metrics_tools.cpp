/** @file metrics_tools.cpp The tools' four families — a call by its registry label and outcome, the call's time, the
    scope guard's refusals and the retrieval metatool's lookups — built into the registry metrics.cpp creates */

/* Split from metrics.cpp by the 500-line ceiling, as metrics_image.cpp and metrics_web.cpp were: the families one
   feature reports are one responsibility, apart from the exposer and from the calls a domain makes. */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <prometheus/counter.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <cstddef>
#include <vector>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_tool_families(Impl& impl) {
    /* Every call by its registry label and outcome, and the same call's time. A tool's name, its arguments and its
       result are the model's words, so neither is ever a label; the label set is the enum, and it is complete before
       the first call. */
    auto& tool_calls = prometheus::BuildCounter()
                           .Name("tool_calls_total")
                           .Help("Tool calls by tool and outcome: ok, refused (the model corrects) or error")
                           .Register(*impl.registry);
    for (const auto tool : kToolNames) {
        for (const auto status : kToolStatuses) {
            impl.tool_calls.at(static_cast<std::size_t>(tool)).at(static_cast<std::size_t>(status)) =
                &tool_calls.Add({{"tool", label(tool)}, {"status", label(status)}});
        }
    }
    auto& tool_latency = prometheus::BuildHistogram()
                             .Name("tool_latency_seconds")
                             .Help("Time of one tool call, from the argument gate to the answer")
                             .Register(*impl.registry);
    for (const auto tool : kToolNames) {
        impl.tool_latency.at(static_cast<std::size_t>(tool)) = &tool_latency.Add(
            {{"tool", label(tool)}}, std::vector<double>(kToolCallBuckets.begin(), kToolCallBuckets.end()));
    }

    /* The scope guard's own family: one series per tool label, so a refusal is visible before the first call. The
   argument it refused — a chat or a user id — never becomes a label. */
    auto& tool_scope_refused = prometheus::BuildCounter()
                                   .Name("tool_scope_refused_total")
                                   .Help("Tool calls refused before any provider ran: an argument named another chat "
                                         "or user")
                                   .Register(*impl.registry);
    for (const auto tool : kToolNames) {
        impl.tool_scope_refused.at(static_cast<std::size_t>(tool)) = &tool_scope_refused.Add({{"tool", label(tool)}});
    }

    /* The metatool's own family: one series per ranking outcome, and an intent never becomes one. */
    auto& tool_lookups = prometheus::BuildCounter()
                             .Name("tool_lookup_total")
                             .Help("Tool lookups by what the ranking produced: ok, empty or fallback")
                             .Register(*impl.registry);
    for (const auto status : kToolLookupStatuses) {
        impl.tool_lookups.at(static_cast<std::size_t>(status)) = &tool_lookups.Add({{"status", label(status)}});
    }
}

} // namespace aw::smlq_sfw::telemetry
