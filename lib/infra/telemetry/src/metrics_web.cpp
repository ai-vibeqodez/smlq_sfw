/** @file metrics_web.cpp The web's families — the source's fetches by outcome, a fetch's time and the body bytes read
    from the web, the poll's offered documents by what became of them, and the chunk search's time and hits — built into
    the registry metrics.cpp creates */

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
    /* One document the poll offered the store, one outcome: a repeat is the ordinary answer of a quiet feed, so the
       series exist before the first poll and an operator reads stored against duplicate. The address is never a
       label. */
    auto& items = prometheus::BuildCounter()
                      .Name("web_items_total")
                      .Help("Documents the feed poll offered the store: stored, duplicate (the dedup window or an "
                            "unchanged excerpt) or error")
                      .Register(*impl.registry);
    for (const auto status : kWebItemStatuses) {
        impl.web_items.at(static_cast<std::size_t>(status)) = &items.Add({{"status", label(status)}});
    }
    /* The chunk search a turn makes: its time and the hits it answered, over the same buckets as the conversation
       search — the window is bounded and the answer is at most eight, so 8 is the top bucket here too. */
    impl.web_search = &prometheus::BuildHistogram()
                           .Name("web_search_latency_seconds")
                           .Help("Time of one web chunk search over the bounded candidate window; the query embedding "
                                 "is Recall's and is excluded")
                           .Register(*impl.registry)
                           .Add({}, std::vector<double>(kSearchBuckets.begin(), kSearchBuckets.end()));
    impl.web_search_hits = &prometheus::BuildHistogram()
                                .Name("web_search_hits")
                                .Help("Chunks one successful web search returned; zero is a real answer and the turn "
                                      "falls back to the newest documents")
                                .Register(*impl.registry)
                                .Add({}, std::vector<double>(kSearchHitBuckets.begin(), kSearchHitBuckets.end()));
}

} // namespace aw::smlq_sfw::telemetry
