/** @file speech_test.cpp scripted transport: the multipart request shape, the one retry and its two refusals, the cache
    identity, the counters — and the one thing the logs must never carry: the note or its text */

#include "speech/speech_transcriber.hpp"

#include "core/trace_id.hpp"
#include "http_fake.hpp"
#include "log_capture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::speech {
namespace {

namespace http = aw::smlq_sfw::infra::http;

/* The clock the latency histogram is timed with; the value it produces is never asserted, only that the call happens. */
std::chrono::steady_clock::time_point now() {
    return std::chrono::steady_clock::now();
}

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

/* One test's object graph: the scripted transport, the recorder and the transcriber under test, so a case says only
   what is different about it. Declared in this order, the transcriber (and its worker thread) goes away first. */
struct Fixture {
    std::shared_ptr<testing::ScriptedTransport> transport = std::make_shared<testing::ScriptedTransport>();

    struct Recorder final : core::ITelemetry {
        std::vector<core::TranscriptionStatus> requests;
        std::size_t latencies = 0;

        void transcription_request(core::TranscriptionStatus status) override { requests.push_back(status); }
        void observe_transcription_latency(std::chrono::duration<double>) override { ++latencies; }
    };
    std::shared_ptr<Recorder> telemetry = std::make_shared<Recorder>();

    SpeechTranscriber transcriber{transport,
                                  SpeechTranscriberOptions{.endpoint = "http://speech:8000",
                                                           .model = "whisper-test",
                                                           .retry_delay = std::chrono::milliseconds{1}},
                                  telemetry, now};
};

core::media::AudioRequest request(std::string bytes, std::string language = {}) {
    return core::media::AudioRequest{
        .trace_id = trace(), .bytes = std::move(bytes), .mime = "audio/ogg", .language = std::move(language)};
}

/* The boundary the adapter named in the media type, so the body can be read against it without knowing the digest. */
std::string boundary_of(const std::string& content_type) {
    constexpr std::string_view kPrefix = "multipart/form-data; boundary=";
    REQUIRE(content_type.starts_with(kPrefix));
    return content_type.substr(kPrefix.size());
}

} // namespace

TEST_CASE("speech: a note is one multipart POST to /v1/audio/transcriptions", "[speech]") {
    Fixture f;
    f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"Привет","language":"ru"})", {}});
    auto result = f.transcriber.transcribe(request("voice-bytes", "ru"), {}).result();
    REQUIRE(result);
    CHECK(result->text == "Привет");
    CHECK(result->language == "ru");
    REQUIRE(f.transport->calls.load() == 1);
    CHECK(f.transport->urls.at(0) == "http://speech:8000/v1/audio/transcriptions");
    /* The deadline the options and docs/LLM.md name. */
    CHECK(f.transport->total_timeouts.at(0) == std::chrono::milliseconds{20000});

    const auto boundary = boundary_of(f.transport->content_types.at(0));
    const auto& body = f.transport->bodies.at(0);
    /* The parts, in the order the service reads them, each opened by the boundary the media type named. */
    CHECK(body.contains("--" + boundary + "\r\n"));
    CHECK(body.contains("Content-Disposition: form-data; name=\"model\"\r\n\r\nwhisper-test\r\n"));
    CHECK(body.contains("Content-Disposition: form-data; name=\"language\"\r\n\r\nru\r\n"));
    CHECK(body.contains("Content-Disposition: form-data; name=\"file\"; filename=\"voice.ogg\"\r\n"));
    CHECK(body.contains("Content-Type: audio/ogg\r\n\r\n"));
    CHECK(body.contains("\r\nvoice-bytes\r\n"));
    CHECK(body.ends_with("--" + boundary + "--\r\n"));
    /* The counters: one request, one latency, no cache hit. */
    CHECK(f.telemetry->requests == std::vector{core::TranscriptionStatus::ok});
    CHECK(f.telemetry->latencies == 1);
}

TEST_CASE("speech: an omitted language sends no part for it", "[speech]") {
    Fixture f;
    f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"hey"})", {}});
    auto result = f.transcriber.transcribe(request("voice-bytes"), {}).result();
    REQUIRE(result);
    CHECK(result->language.empty());
    CHECK_FALSE(f.transport->bodies.at(0).contains("name=\"language\""));
}

TEST_CASE("speech: a transient failure is retried once and a bad request is not", "[speech]") {
    SECTION("HTTP 500 then a success: one retry, the same bytes") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{500, "", {}});
        f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"second try"})", {}});
        auto result = f.transcriber.transcribe(request("voice-bytes"), {}).result();
        REQUIRE(result);
        CHECK(result->text == "second try");
        REQUIRE(f.transport->calls.load() == 2);
        CHECK(f.transport->bodies.at(0) == f.transport->bodies.at(1));
        CHECK(f.telemetry->requests == std::vector{core::TranscriptionStatus::ok});
    }
    SECTION("two transient failures: the one retry is all there is") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{503, "", {}});
        f.transport->replies.emplace_back(http::HttpResponse{503, "", {}});
        auto result = f.transcriber.transcribe(request("voice-bytes"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::transcription_fail);
        CHECK(f.transport->calls.load() == 2);
        CHECK(f.telemetry->requests == std::vector{core::TranscriptionStatus::error});
    }
    SECTION("HTTP 400 is the client's bug and is not repeated") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{400, R"({"error":"bad"})", {}});
        auto result = f.transcriber.transcribe(request("voice-bytes"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::transcription_fail);
        CHECK(f.transport->calls.load() == 1);
    }
}

TEST_CASE("speech: a deadline ends the call once and is counted apart", "[speech]") {
    Fixture f;
    f.transport->replies.emplace_back(
        std::unexpected(core::Error{core::ErrorCode::http_timeout, "curl: timeout", trace()}));
    auto result = f.transcriber.transcribe(request("voice-bytes"), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::transcription_fail);
    /* A second twenty-second wait is a worse answer than the first, so the deadline is not retried. */
    CHECK(f.transport->calls.load() == 1);
    CHECK(f.telemetry->requests == std::vector{core::TranscriptionStatus::timeout});
}

TEST_CASE("speech: the answer must be one JSON object with a text", "[speech]") {
    const std::vector answers{std::string{"not json"}, std::string{R"({"text":42})"}, std::string{"[]"}};
    for (const auto& answer : answers) {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{200, answer, {}});
        auto result = f.transcriber.transcribe(request("voice-bytes"), {}).result();
        INFO("answer: " << answer);
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::transcription_fail);
        CHECK(f.telemetry->requests == std::vector{core::TranscriptionStatus::error});
    }
}

/* The cache's whole purpose: the same note is transcribed once. The key is the digest of the model and the bytes, so a
   second call with the same two is a hit, and different bytes or another model is not. */
TEST_CASE("speech: the same note is transcribed once and a different one again", "[speech]") {
    SECTION("the same bytes are one request") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"Привет"})", {}});
        REQUIRE(f.transcriber.transcribe(request("voice-bytes"), {}).result());
        auto second = f.transcriber.transcribe(request("voice-bytes"), {}).result();
        REQUIRE(second);
        CHECK(second->text == "Привет");
        CHECK(f.transport->calls.load() == 1);
        /* A hit made no request, so it moved no counter. */
        CHECK(f.telemetry->requests.size() == 1);
        CHECK(f.telemetry->latencies == 1);
    }
    SECTION("other bytes are another request") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"one"})", {}});
        f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"two"})", {}});
        REQUIRE(f.transcriber.transcribe(request("voice-bytes"), {}).result());
        auto second = f.transcriber.transcribe(request("other-bytes"), {}).result();
        REQUIRE(second);
        CHECK(second->text == "two");
        CHECK(f.transport->calls.load() == 2);
    }
    SECTION("a failure is not cached: the next call asks again") {
        Fixture f;
        f.transport->replies.emplace_back(http::HttpResponse{400, "", {}});
        f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"again"})", {}});
        REQUIRE_FALSE(f.transcriber.transcribe(request("voice-bytes"), {}).result());
        auto second = f.transcriber.transcribe(request("voice-bytes"), {}).result();
        REQUIRE(second);
        CHECK(second->text == "again");
        CHECK(f.transport->calls.load() == 2);
    }
}

TEST_CASE("speech: an empty note is refused before any request", "[speech]") {
    Fixture f;
    auto result = f.transcriber.transcribe(request(""), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::transcription_fail);
    CHECK(f.transport->calls.load() == 0);
    CHECK(f.telemetry->requests.empty());
}

/* Never the note, never the transcript: a log line names the trace, the sizes and the code, and nothing else. This is
   the check RULE-CHAT-13's no-content rule rests on. */
TEST_CASE("speech: a log line carries neither the note nor its text", "[speech]") {
    testing::LogCapture logs;
    Fixture f;
    f.transport->replies.emplace_back(http::HttpResponse{200, R"({"text":"секретный текст"})", {}});
    REQUIRE(f.transcriber.transcribe(request("voice-bytes"), {}).result());
    f.transport->replies.emplace_back(http::HttpResponse{400, "", {}});
    REQUIRE_FALSE(f.transcriber.transcribe(request("other-bytes"), {}).result());

    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "speech: transcribed").empty());
    for (const auto& line : logs.lines()) {
        CHECK_FALSE(line.contains("секретный текст"));
        CHECK_FALSE(line.contains("voice-bytes"));
        CHECK_FALSE(line.contains("other-bytes"));
    }
}

} // namespace aw::smlq_sfw::infra::speech
