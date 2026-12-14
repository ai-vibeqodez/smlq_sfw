/** @file metrics_rerank.cpp The recall reranker's families — the stage's outcome and the call's time — built into
    the registry metrics.cpp creates */

/* Split from metrics.cpp by the 500-line ceiling, as metrics_web.cpp was: the two families one feature reports are
   one responsibility, apart from the server and from the calls a domain makes. */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <prometheus/counter.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <vector>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_rerank_families(Impl& impl) {
    /* The stage's decision, not only a network call: `disabled` means no call ran (the endpoint is unset or fewer than
       two candidates), and `error` the fail-open call that kept cosine order. The query, candidates and scores are
       never labels. */
    auto& requests = prometheus::BuildCounter()
                         .Name("rerank_requests_total")
                         .Help("Recall rerank stages by outcome: ok, disabled or error")
                         .Register(*impl.registry);
    for (const auto status : kRerankStatuses)
        impl.reranks.at(static_cast<std::size_t>(status)) = &requests.Add({{"status", label(status)}});
    impl.rerank_latency = &prometheus::BuildHistogram()
                               .Name("rerank_latency_seconds")
                               .Help("Time of one recall rerank call, its query and candidates excluded from labels")
                               .Register(*impl.registry)
                               .Add({}, std::vector<double>(kRerankBuckets.begin(), kRerankBuckets.end()));
}

} // namespace aw::smlq_sfw::telemetry
