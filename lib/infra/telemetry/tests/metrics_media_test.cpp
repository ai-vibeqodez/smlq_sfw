/** @file metrics_media_test.cpp The media family and the four clients behind it: every series exists at zero before
    the first media arrives, and an event moves exactly its series. */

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

TEST_CASE("telemetry: media, hearing, seeing and speech are counted by kind and outcome", "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    SECTION("every series exists at zero before the first media arrives") {
        const auto text = telemetry.render();
        /* The media family: every kind and both outcomes exist before the first media arrives. */
        REQUIRE(has(text, R"(media_received_total{kind="voice",status="accepted"} 0)"));
        REQUIRE(has(text, R"(media_received_total{kind="photo",status="dropped"} 0)"));
        REQUIRE(has(text, R"(media_received_total{kind="unknown",status="accepted"} 0)"));
        REQUIRE(has(text, R"(media_received_total{kind="sticker",status="dropped"} 0)"));
        REQUIRE(has(text, R"(media_received_total{kind="video_note",status="accepted"} 0)"));
        /* The hearing path's own two: all three outcomes exist at zero, so a dashboard does not come alive with the
           first failed transcription. */
        REQUIRE(has(text, R"(transcription_requests_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(transcription_requests_total{status="error"} 0)"));
        REQUIRE(has(text, R"(transcription_requests_total{status="timeout"} 0)"));
        REQUIRE(has(text, "transcription_latency_seconds_count 0"));
        /* The seeing path's pair, likewise at zero before the first image. */
        REQUIRE(has(text, R"(vision_requests_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(vision_requests_total{status="error"} 0)"));
        REQUIRE(has(text, R"(vision_requests_total{status="timeout"} 0)"));
        REQUIRE(has(text, "vision_latency_seconds_count 0"));
        /* The speech path's pair, likewise at zero before the first voice note is asked for. */
        REQUIRE(has(text, R"(tts_requests_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(tts_requests_total{status="error"} 0)"));
        REQUIRE(has(text, R"(tts_requests_total{status="timeout"} 0)"));
        REQUIRE(has(text, "tts_latency_seconds_count 0"));
        /* The speech cache's pair: the hits before the first one, and the bytes before the first note is kept. */
        REQUIRE(has(text, "tts_cache_hits_total 0\n"));
        REQUIRE(has(text, "tts_cache_bytes 0\n"));
        /* The web source's three exist before the first fetch: every outcome, the fetch's time and the bytes read. */
        REQUIRE(has(text, R"(web_fetch_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(web_fetch_total{status="rejected"} 0)"));
        REQUIRE(has(text, R"(web_fetch_total{status="error"} 0)"));
        REQUIRE(has(text, R"(web_fetch_total{status="timeout"} 0)"));
        REQUIRE(has(text, "web_fetch_latency_seconds_count 0"));
        REQUIRE(has(text, "web_bytes 0\n"));
        /* The poll's family exists before the first poll: every outcome of a document it offered the store. */
        REQUIRE(has(text, R"(web_items_total{status="stored"} 0)"));
        REQUIRE(has(text, R"(web_items_total{status="duplicate"} 0)"));
        REQUIRE(has(text, R"(web_items_total{status="error"} 0)"));
        /* The chunk search's two, likewise at zero before the first turn asks the store for chunks. */
        REQUIRE(has(text, "web_search_latency_seconds_count 0"));
        REQUIRE(has(text, "web_search_hits_count 0"));
        /* The image generator's four exist before the first picture is asked for: one series per outcome, the job's
           time, the queue's depth and the one kind of generated media this build can send. */
        REQUIRE(has(text, R"(image_generation_total{status="ok"} 0)"));
        REQUIRE(has(text, R"(image_generation_total{status="job_fail"} 0)"));
        REQUIRE(has(text, R"(image_generation_total{status="output_invalid"} 0)"));
        REQUIRE(has(text, R"(image_generation_total{status="timeout"} 0)"));
        REQUIRE(has(text, "image_job_latency_seconds_count 0"));
        REQUIRE(has(text, "image_job_queue_depth 0\n"));
        REQUIRE(has(text, R"(generated_media_bytes{kind="image"} 0)"));
        REQUIRE(has(text, R"(generated_media_bytes{kind="audio"} 0)"));
    }

    /* The media family answers "how much media arrived, and how much of it was answered": the labels are the kind a
       message carried and the filter's own answer, never a file id, a path or a duration. */
    SECTION("media is counted by the kind it carried and the filter's answer") {
        telemetry.media_received(core::channel::MediaKind::voice, core::MediaStatus::accepted);
        telemetry.media_received(core::channel::MediaKind::photo, core::MediaStatus::dropped);
        telemetry.media_received(core::channel::MediaKind::photo, core::MediaStatus::dropped);
        telemetry.media_received(core::channel::MediaKind::sticker, core::MediaStatus::accepted);
        telemetry.media_received(core::channel::MediaKind::video_note, core::MediaStatus::dropped);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(media_received_total{kind="voice",status="accepted"} 1)"));
        REQUIRE(has(text, R"(media_received_total{kind="photo",status="dropped"} 2)"));
        REQUIRE(has(text, R"(media_received_total{kind="voice",status="dropped"} 0)"));
        REQUIRE(has(text, R"(media_received_total{kind="document",status="accepted"} 0)"));
        REQUIRE(has(text, R"(media_received_total{kind="sticker",status="accepted"} 1)"));
        REQUIRE(has(text, R"(media_received_total{kind="video_note",status="dropped"} 1)"));
        REQUIRE(has(text, R"(media_received_total{kind="video_note",status="accepted"} 0)"));
    }

    /* A transcription is the hearing path's one network call, and a failed one leaves no reply behind: the counters
       are how an unavailable or a slow speech service is noticed at all. A cache hit makes no call and moves none. */
    SECTION("a transcription moves its counter and its latency under the outcome it had") {
        telemetry.transcription_request(core::TranscriptionStatus::ok);
        telemetry.transcription_request(core::TranscriptionStatus::error);
        telemetry.transcription_request(core::TranscriptionStatus::timeout);
        telemetry.observe_transcription_latency(std::chrono::milliseconds(1500));
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(transcription_requests_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(transcription_requests_total{status="error"} 1)"));
        REQUIRE(has(text, R"(transcription_requests_total{status="timeout"} 1)"));
        REQUIRE(has(text, "transcription_latency_seconds_count 1"));
        /* The histogram resolves the adapter's 20-second deadline, so a cut call is the last bucket and not +Inf. */
        REQUIRE(has(text, R"(transcription_latency_seconds_bucket{le="20"} 1)"));
        REQUIRE(has(text, R"(transcription_latency_seconds_bucket{le="1"} 0)"));
    }

    /* A description is the seeing path's one network call, on the reply's critical path: the counters are how an
       unavailable projector or a slow one is noticed. */
    SECTION("a description moves its counter and its latency under the outcome it had") {
        telemetry.vision_request(core::VisionStatus::ok);
        telemetry.vision_request(core::VisionStatus::error);
        telemetry.vision_request(core::VisionStatus::timeout);
        telemetry.observe_vision_latency(std::chrono::milliseconds(2500));
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(vision_requests_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(vision_requests_total{status="error"} 1)"));
        REQUIRE(has(text, R"(vision_requests_total{status="timeout"} 1)"));
        REQUIRE(has(text, "vision_latency_seconds_count 1"));
        /* The histogram resolves the adapter's 30-second deadline, so a cut call is the last bucket and not +Inf. */
        REQUIRE(has(text, R"(vision_latency_seconds_bucket{le="30"} 1)"));
        REQUIRE(has(text, R"(vision_latency_seconds_bucket{le="1"} 0)"));
    }

    /* A synthesis is the speech path's one network call, and a failed one leaves no voice note: the counters are how
       an unavailable Piper service or a slow one is noticed. */
    SECTION("a synthesis moves its counter and its latency under the outcome it had") {
        telemetry.tts_request(core::TtsStatus::ok);
        telemetry.tts_request(core::TtsStatus::error);
        telemetry.tts_request(core::TtsStatus::timeout);
        telemetry.observe_tts_latency(std::chrono::seconds(12));
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(tts_requests_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(tts_requests_total{status="error"} 1)"));
        REQUIRE(has(text, R"(tts_requests_total{status="timeout"} 1)"));
        REQUIRE(has(text, "tts_latency_seconds_count 1"));
        /* The histogram resolves the adapter's 120-second deadline, so a cut call is the last bucket and not +Inf. */
        REQUIRE(has(text, R"(tts_latency_seconds_bucket{le="120"} 1)"));
        REQUIRE(has(text, R"(tts_latency_seconds_bucket{le="5"} 0)"));
        /* A cache hit is no synthesis: it moves its own counter and leaves both of these alone — and the store's
           bytes are a gauge, set to what the directory holds rather than counted up. */
        REQUIRE(has(text, "tts_cache_hits_total 0\n"));
        telemetry.tts_cache_hit();
        telemetry.set_tts_cache_bytes(4096);
        REQUIRE(has(telemetry.render(), "tts_cache_hits_total 1\n"));
        REQUIRE(has(telemetry.render(), "tts_cache_bytes 4096\n"));
        REQUIRE(has(telemetry.render(), "tts_requests_total{status=\"ok\"} 1"));
        REQUIRE(has(telemetry.render(), "tts_latency_seconds_count 1"));
        /* The web source's three: each outcome once, one observed time inside its bucket, and the bytes of the one
           body taken — summed, never labelled by the address. */
        telemetry.web_fetch(core::WebFetchStatus::ok);
        telemetry.web_fetch(core::WebFetchStatus::rejected);
        telemetry.web_fetch(core::WebFetchStatus::error);
        telemetry.web_fetch(core::WebFetchStatus::timeout);
        telemetry.observe_web_fetch_latency(std::chrono::milliseconds(250));
        telemetry.web_bytes(1048576);
        telemetry.web_bytes(10);
        const auto web = telemetry.render();
        REQUIRE(has(web, R"(web_fetch_total{status="ok"} 1)"));
        REQUIRE(has(web, R"(web_fetch_total{status="rejected"} 1)"));
        REQUIRE(has(web, R"(web_fetch_total{status="error"} 1)"));
        REQUIRE(has(web, R"(web_fetch_total{status="timeout"} 1)"));
        REQUIRE(has(web, R"(web_fetch_latency_seconds_bucket{le="0.25"} 1)"));
        REQUIRE(has(web, R"(web_fetch_latency_seconds_bucket{le="10"} 1)"));
        REQUIRE(has(web, "web_bytes 1048586\n"));
        /* The chunk search's two: one time inside its bucket, and the hits of the one successful search. */
        telemetry.observe_web_search(std::chrono::microseconds(300));
        telemetry.web_search_hits(5);
        REQUIRE(has(telemetry.render(), "web_search_latency_seconds_count 1"));
        REQUIRE(has(telemetry.render(), R"(web_search_latency_seconds_bucket{le="0.0005"} 1)"));
        REQUIRE(has(telemetry.render(), "web_search_hits_count 1"));
        REQUIRE(has(telemetry.render(), R"(web_search_hits_bucket{le="8"} 1)"));
    }

    /* An image job is bounded by the generator's ten-minute deadline, queue wait included, so the histogram resolves
       that bound: a job the deadline cut is the last bucket and not +Inf. The media that left is a byte count. */
    SECTION("an image generation moves its outcome, its time, the queue depth and the media sent") {
        telemetry.image_generation(core::ImageGenerationStatus::ok);
        telemetry.image_generation(core::ImageGenerationStatus::timeout);
        telemetry.observe_image_job(std::chrono::seconds(600));
        telemetry.set_image_queue_depth(2);
        telemetry.generated_media_bytes(core::GeneratedMediaKind::image, 4096);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(image_generation_total{status="ok"} 1)"));
        REQUIRE(has(text, R"(image_generation_total{status="timeout"} 1)"));
        REQUIRE(has(text, R"(image_generation_total{status="job_fail"} 0)"));
        REQUIRE(has(text, "image_job_latency_seconds_count 1"));
        REQUIRE(has(text, R"(image_job_latency_seconds_bucket{le="600"} 1)"));
        REQUIRE(has(text, R"(image_job_latency_seconds_bucket{le="1"} 0)"));
        REQUIRE(has(text, "image_job_queue_depth 2\n"));
        REQUIRE(has(text, R"(generated_media_bytes{kind="image"} 4096)"));
    }

    /* A polled document is counted by what the store did with it: a repeat is the ordinary answer of an unchanged
       feed, a store failure the one an operator looks for. */
    SECTION("a polled document moves its counter under its outcome") {
        telemetry.web_item(core::WebItemStatus::stored);
        telemetry.web_item(core::WebItemStatus::duplicate);
        telemetry.web_item(core::WebItemStatus::duplicate);
        telemetry.web_item(core::WebItemStatus::error);
        const auto text = telemetry.render();
        REQUIRE(has(text, R"(web_items_total{status="stored"} 1)"));
        REQUIRE(has(text, R"(web_items_total{status="duplicate"} 2)"));
        REQUIRE(has(text, R"(web_items_total{status="error"} 1)"));
        /* The poll moves no fetch counter: the source counted the fetch already. */
        REQUIRE(has(text, R"(web_fetch_total{status="ok"} 0)"));
    }
}
