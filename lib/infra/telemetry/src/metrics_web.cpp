/** @file metrics_web.cpp The web source's three families — its fetches by outcome, a fetch's time and the body bytes
    read from the web — built into the registry metrics.cpp creates */

/* Split from metrics.cpp by the 500-line ceiling, as metrics_image.cpp was: the families one feature reports are one
   responsibility, apart from the exposer and from the calls a domain makes. */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <prometheus/counter.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <vector>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_web_families(Impl& impl) {
    /* One fetch, one outcome: a feed that is down, a page the caps refuse and a deadline each have their series
       before the first poll, so an unusable feed is a counter and not an absence. The address is never a label. */
    auto& fetches = prometheus::BuildCounter()
                        .Name("web_fetch_total")
                        .Help("Web fetches by outcome: ok, rejected (the address rule or a cap), error or timeout")
                        .Register(*impl.registry);
    for (const auto status : kWebFetchStatuses) {
        impl.web_fetches.at(static_cast<std::size_t>(status)) = &fetches.Add({{"status", label(status)}});
    }
    impl.web_fetch_latency = &prometheus::BuildHistogram()
                                  .Name("web_fetch_latency_seconds")
                                  .Help("Time of one web fetch, its redirects included; an address refused before any "
                                        "request reports none")
                                  .Register(*impl.registry)
                                  .Add({}, std::vector<double>(kWebFetchBuckets.begin(), kWebFetchBuckets.end()));
    /* What this process read from the web, in bytes: the size of each 2xx body it took, summed — never the address
       it came from, and nothing for a body the cap refused. */
    impl.web_bytes = &prometheus::BuildCounter()
                          .Name("web_bytes")
                          .Help("Body bytes read from the web, by the size of each 2xx answer taken")
                          .Register(*impl.registry)
                          .Add({});
}

} // namespace aw::smlq_sfw::telemetry
