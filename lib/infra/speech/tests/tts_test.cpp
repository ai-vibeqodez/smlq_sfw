/** @file tts_test.cpp scripted connection: the synthesize frame, the audio read back as an OGG/Opus note, the bounds
    refused before any connection, the frames this client cannot read, the deadline — and no text or audio in a log
    line */

#include "speech/wyoming_tts_client.hpp"

#include "core/trace_id.hpp"
#include "log_capture.hpp"
#include "opus_encoder.hpp"
#include "wyoming_fake.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace aw::smlq_sfw::infra::speech {
namespace {

namespace testing = aw::smlq_sfw::infra::speech::testing;
namespace media = core::media;

std::chrono::steady_clock::time_point now() {
    return std::chrono::steady_clock::now();
}

core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

media::SpeechRequest request(std::string text, std::string voice = {}, double speed = 1.0) {
    return media::SpeechRequest{
        .trace_id = trace(), .text = std::move(text), .voice = std::move(voice), .speed = speed};
}

/* One test's object graph: the scripted connection, the recorder and the client under test, so a case says only
   what is different about it. Declared in this order, the client (and its worker thread) goes away first. */
struct Fixture {
    std::shared_ptr<testing::Script> script = std::make_shared<testing::Script>();
    std::shared_ptr<testing::Recorder> telemetry = std::make_shared<testing::Recorder>();
    int opened = 0;

    explicit Fixture(WyomingTtsOptions options = WyomingTtsOptions{})
        : client(factory(), options, telemetry, now) {}

    /* Every connection speaks the fixture's script, so a case sets the answer before the call and reads what was
       written after it. */
    WyomingConnectionFactory factory() {
        return [this](std::string_view host,
                      std::uint16_t port) -> std::expected<std::unique_ptr<WyomingConnection>, std::string> {
            ++opened;
            REQUIRE(host == "tts");
            REQUIRE(port == 10200);
            return std::make_unique<testing::ScriptedConnection>(script);
        };
    }

    WyomingTtsClient client;
};

/* The synthesize frame as the service reads it: a header naming the data's length, then the data. */
std::string expected_frame(std::string_view text, std::string_view voice) {
    nlohmann::json data = {{"text", text}};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    if (!voice.empty()) data["voice"] = nlohmann::json{{"name", voice}};
    const std::string body = data.dump();
    return nlohmann::json{{"type", "synthesize"}, {"data_length", body.size()}}.dump() + "\n" + body;
}

} // namespace

/* The happy path, read against the service's own frame form (docs/LLM.md § Speech: the synthesizer): one synthesize
   event in, audio-start and audio-chunk frames and audio-stop out, and the PCM back as a voice note. */
TEST_CASE("speech: a request is one synthesize frame and the audio comes back as an OGG/Opus note", "[speech]") {
    Fixture f;
    f.script->incoming = testing::audio_answer(22050, testing::pcm_of_sine(440, 22050, 22050, 8000));
    auto result = f.client.synthesize(request("Привет, как дела?", "ru_RU-dmitri-medium"), {}).result();
    REQUIRE(result);
    CHECK(result->container == "audio/ogg");
    REQUIRE(result->audio.size() > 0);
    /* The container's magic bytes, and the check the adapter makes before it lets one leave. */
    CHECK(result->audio.starts_with("OggS"));
    CHECK(result->audio.contains("OpusHead"));
    CHECK(result->audio.contains("OpusTags"));
    CHECK(check_ogg_opus(result->audio).has_value());

    CHECK(f.script->written == expected_frame("Привет, как дела?", "ru_RU-dmitri-medium"));
    CHECK(f.opened == 1);
    /* The counters: one request, one latency, under `ok`. */
    REQUIRE(f.telemetry->requests.size() == 1);
    CHECK(f.telemetry->requests.at(0) == core::TtsStatus::ok);
    CHECK(f.telemetry->latencies == 1);
}

TEST_CASE("speech: an omitted voice names none, and a silence of nothing is no note", "[speech]") {
    SECTION("no voice: the service's own default is what is asked for") {
        Fixture f;
        f.script->incoming = testing::audio_answer(16000, testing::pcm_of_sine(440, 16000, 1600, 8000));
        REQUIRE(f.client.synthesize(request("держи"), {}).result());
        CHECK(f.script->written == expected_frame("держи", ""));
    }
    SECTION("a service that announces audio and sends none: the encoder's refusal, not an empty note") {
        Fixture f;
        f.script->incoming = testing::audio_answer(22050, "");
        auto result = f.client.synthesize(request("держи"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::tts_synthesis_fail);
        CHECK(f.telemetry->requests.size() == 1);
        CHECK(f.telemetry->requests.at(0) == core::TtsStatus::error);
    }
}

/* The bounds are the adapter's own, checked before a connection is opened: no request is made, so no counter moves
   (docs/LLM.md § Speech: the synthesizer — `voice.max_chars`, a voice name, a speed of 0.5-2.0). */
TEST_CASE("speech: the bounds are checked before any connection is opened", "[speech]") {
    WyomingTtsOptions options;
    options.max_chars = 10;
    const double nan = std::nan("");
    const std::vector<media::SpeechRequest> refused{
        request(""),                     /* no text */
        request("двенадцать букв"),      /* 15 code points: past the bound */
        request("норм", "", 0.49),       /* too slow */
        request("норм", "", 2.01),       /* too fast */
        request("норм", "", nan),        /* not a number */
        request("норм", "ru\n_RU", 1.0), /* a control byte in the voice name */
        request("норм", std::string(201, 'v'), 1.0),
    };
    for (const auto& asked : refused) {
        INFO("text: " << asked.text << " speed: " << asked.speed);
        Fixture f{options};
        auto result = f.client.synthesize(asked, {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::media_unsupported);
        CHECK(f.opened == 0);
        CHECK(f.telemetry->requests.empty());
    }

    /* The two ends of the speed range are taken, and exactly ten code points are. */
    for (const double speed : {0.5, 2.0}) {
        Fixture f{options};
        f.script->incoming = testing::audio_answer(22050, testing::pcm_of_sine(440, 22050, 2205, 8000));
        REQUIRE(f.client.synthesize(request("привет мир", "ru", speed), {}).result());
        CHECK(f.opened == 1);
    }
}

/* Everything after the connection opens is one code: the note simply is not made, and the reason is this client's
   own. Each section is a frame this client will not read as a note. */
TEST_CASE("speech: a frame this client cannot read is a failure, not a note", "[speech]") {
    const std::string pcm = testing::pcm_of_sine(440, 22050, 2205, 8000);
    const nlohmann::json mono{{"rate", 22050}, {"width", 2}, {"channels", 1}, {"timestamp", nullptr}};
    const nlohmann::json stereo{{"rate", 22050}, {"width", 2}, {"channels", 2}, {"timestamp", nullptr}};
    const nlohmann::json eight_bit{{"rate", 22050}, {"width", 1}, {"channels", 1}, {"timestamp", nullptr}};

    const std::vector<std::pair<std::string, std::string>> answers{
        {"the service closed the connection before the audio ended",
         testing::frame("audio-start", mono) + testing::frame("audio-chunk", mono, pcm)},
        {"the service reported an error (VoiceNotFoundError)",
         testing::frame("error", {{"text", "no voice for 'секретный текст'"}, {"code", "VoiceNotFoundError"}})},
        {"a frame header is not one JSON object", "not json\n"},
        {"a frame header names no type", "{\"data_length\":2}\n{}"},
        {"the service answered audio of a shape this client does not take (width 2, 2 channels)",
         testing::audio_answer(22050, pcm, 2, 2)},
        {"the service answered audio of a shape this client does not take (width 1, 1 channels)",
         testing::audio_answer(22050, pcm, 1, 1)},
        {"the service changed the audio's shape inside one note",
         testing::frame("audio-start", mono) + testing::frame("audio-chunk", stereo, pcm)},
        {"a chunk cut a sample in half",
         testing::frame("audio-start", mono) + testing::frame("audio-chunk", mono, std::string(3, '\0'))},
        {"a frame names a length this client does not read",
         "{\"type\":\"audio-chunk\",\"payload_length\":99999999}\n"},
        {"the service closed the connection inside a frame",
         [&] {
             const std::string whole = testing::frame("audio-chunk", mono, pcm);
             return whole.substr(0, whole.size() - 10);
         }()},
        {"an event this client does not read: info", testing::frame("info", {{"name", "piper"}})},
        {"the service ended the audio before it announced it", testing::frame("audio-stop", {{"timestamp", nullptr}})},
    };
    for (const auto& [reason, answer] : answers) {
        INFO("answer: " << answer.substr(0, 60));
        Fixture f;
        f.script->incoming = answer;
        auto result = f.client.synthesize(request("держи"), {}).result();
        REQUIRE_FALSE(result);
        CHECK(result.error().code == core::ErrorCode::tts_synthesis_fail);
        CHECK(result.error().message == reason);
        CHECK(result.error().trace_id == trace());
        REQUIRE(f.telemetry->requests.size() == 1);
        CHECK(f.telemetry->requests.at(0) == core::TtsStatus::error);
        CHECK(f.telemetry->latencies == 1);
    }
}

/* A service that says nothing is cut by the deadline, and the cut is counted apart from a failure
   (docs/CONFIGURATION.md and docs/LLM.md name the 120-second bound; the case shortens it). */
TEST_CASE("speech: a service that never finishes is cut by the deadline and counted as a timeout", "[speech]") {
    WyomingTtsOptions options;
    options.deadline = std::chrono::milliseconds{30};
    Fixture f{options};
    f.script->closes_at_end = false;
    const auto started = std::chrono::steady_clock::now();
    auto result = f.client.synthesize(request("держи"), {}).result();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == core::ErrorCode::tts_synthesis_fail);
    CHECK(result.error().message == "the service did not finish the synthesis within the deadline");
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds{5});
    REQUIRE(f.telemetry->requests.size() == 1);
    CHECK(f.telemetry->requests.at(0) == core::TtsStatus::timeout);
    /* The defaults the composition root passes (docs/LLM.md § Speech: the synthesizer): two minutes for the whole
       exchange, two seconds to connect, and the documented text bound. */
    CHECK(WyomingTtsOptions{}.deadline == std::chrono::seconds{120});
    CHECK(WyomingTtsOptions{}.connect_timeout == std::chrono::seconds{2});
    CHECK(WyomingTtsOptions{}.max_chars == 1000);
    CHECK(WyomingTtsOptions{}.endpoint == "tcp://tts:10200");
}

TEST_CASE("speech: a cancellation ends a synthesis that has not finished", "[speech]") {
    Fixture f;
    f.script->closes_at_end = false;
    aw::tpl::threading::CancellationTokenSource cancel;
    auto task = f.client.synthesize(request("держи"), cancel.token());
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    cancel.cancel();
    /* Asserted by hand: `std::rethrow_exception` is `[[noreturn]]`, so the statement a Catch2 macro expands after
       the call is unreachable code (MSVC C4702, an error under /WX). */
    bool cancelled = false;
    try {
        [[maybe_unused]] const auto result = task.result();
    } catch (const aw::tpl::OperationCanceledException&) {
        cancelled = true;
    }
    REQUIRE(cancelled);
    /* A shutdown's own ending is not an outcome of the service: nothing is counted. */
    CHECK(f.telemetry->requests.empty());
}

/* Never the text, never a byte of the audio, never the service's own words: a log line names the trace, the sizes
   and the code. This is the check the "never logged at info level" rule of the voice section rests on. */
TEST_CASE("speech: a log line carries neither the text nor the audio nor the service's words", "[speech]") {
    testing::LogCapture logs;
    Fixture f;
    const std::string pcm = testing::pcm_of_sine(440, 22050, 2205, 8000);
    f.script->incoming = testing::audio_answer(22050, pcm);
    REQUIRE(f.client.synthesize(request("секретный текст"), {}).result());
    f.script->incoming = testing::frame("error", {{"text", "cannot say секретный текст"}, {"code", "Boom"}});
    REQUIRE_FALSE(f.client.synthesize(request("секретный текст"), {}).result());
    REQUIRE_FALSE(f.client.synthesize(request(""), {}).result());

    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "speech: synthesized").empty());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::err, "speech: synthesis failed").empty());
    REQUIRE_FALSE(logs.line_containing(spdlog::level::err, "speech: refusing a request").empty());
    for (const auto& line : logs.lines()) {
        CHECK_FALSE(line.contains("секретный текст"));
        CHECK_FALSE(line.contains("cannot say"));
        CHECK_FALSE(line.contains(pcm));
    }
}

/* The connection the composition root makes is a TCP one, so the factory answers a host that cannot be resolved
   with the socket's own reason — which the client then reports under its one code. The socket itself is asserted
   against a loopback listener by platform's tests. */
TEST_CASE("speech: the TCP connection reports a service it cannot reach", "[speech]") {
    const auto connections = tcp_connections(std::chrono::milliseconds{2000});
    auto connection = connections("no such host", 10200);
    REQUIRE_FALSE(connection);
    CHECK_FALSE(connection.error().empty());
}

} // namespace aw::smlq_sfw::infra::speech
