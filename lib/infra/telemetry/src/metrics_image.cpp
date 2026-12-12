/** @file metrics_image.cpp The image generator's four families — its requests by outcome, a job's time, the queue's
    depth and the generated media that left the process — built into the registry metrics.cpp creates */

/* Split from metrics.cpp by the 500-line ceiling, as metrics_report.cpp and metrics_impl.hpp were: the families one
   feature reports are one responsibility, apart from the exposer and from the calls a domain makes. */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

#include <vector>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_image_families(Impl& impl) {
    /* One request, one outcome: a template refused, a service that did not answer, an output not taken or a job cut
       by its deadline each have their series before the first picture is asked for, so an unavailable image service
       is a counter and not an absence. */
    auto& generations = prometheus::BuildCounter()
                            .Name("image_generation_total")
                            .Help("Image-generation requests by outcome: ok, job_fail, output_invalid or timeout")
                            .Register(*impl.registry);
    for (const auto status : kImageGenerationStatuses) {
        impl.image_generations.at(static_cast<std::size_t>(status)) = &generations.Add({{"status", label(status)}});
    }
    impl.image_job_latency = &prometheus::BuildHistogram()
                                  .Name("image_job_latency_seconds")
                                  .Help("Time of one image-generation request, from the call to the picture or to its "
                                        "refusal; the wait for a turn included")
                                  .Register(*impl.registry)
                                  .Add({}, std::vector<double>(kImageJobBuckets.begin(), kImageJobBuckets.end()));
    impl.image_queue_depth = &prometheus::BuildGauge()
                                  .Name("image_job_queue_depth")
                                  .Help("Image-generation requests waiting for the one job and the hourly budget")
                                  .Register(*impl.registry)
                                  .Add({});
    /* What left the process for Telegram, by the medium's kind: a picture that is generated and never sent is not
       here. The bytes are the counter's value, never a label. */
    auto& media = prometheus::BuildCounter()
                      .Name("generated_media_bytes")
                      .Help("Generated media sent into a chat, in bytes, by kind")
                      .Register(*impl.registry);
    for (const auto kind : kGeneratedMediaKinds) {
        impl.generated_media.at(static_cast<std::size_t>(kind)) = &media.Add({{"kind", label(kind)}});
    }
}

} // namespace aw::smlq_sfw::telemetry
