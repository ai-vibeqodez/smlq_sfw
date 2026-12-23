/** @file wyoming_tts_client.cpp The request's frames, the frame reader over one connection, the describe round trip
    behind the cache key, the audio-start/chunk/stop exchange, the encoding — and the counters, with the synthesized
    text in none of it */

#include "speech/wyoming_tts_client.hpp"

#include "opus_encoder.hpp"
#include "speech_cache.hpp"

#include "core/json/read.hpp"
#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::speech {

namespace {

namespace media = core::media;
using Cancel = aw::tpl::threading::CancellationToken;

/* The longest event header this client reads. The reference service's are under 200 bytes, so a frame without a
   newline before this is one nobody sent. */
constexpr std::size_t kMaxHeaderBytes = 4096;
/* The most one frame's payload may hold: the reference service's chunks are 8 KiB and a whole note is a few MiB. */
constexpr std::int64_t kMaxPayloadBytes = 16LL * 1024 * 1024;
/* A Wyoming voice name is a short token such as ru_RU-dmitri-medium; one past this is not a name this client sends. */
constexpr std::size_t kMaxVoiceBytes = 200;

/* The media type the channel uploads the note as. */
constexpr std::string_view kContainer = "audio/ogg";

std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char c) { return (static_cast<unsigned char>(c) & 0xc0U) != 0x80U; }));
}

bool has_control_byte(std::string_view text) {
    return std::ranges::any_of(text, [](char c) { return std::iscntrl(static_cast<unsigned char>(c)) != 0; });
}

/* One Wyoming event off the wire: a type, its data object and, when it carries one, its payload. */
struct Event {
    std::string type;
    nlohmann::json data = nlohmann::json::object();
    std::string payload;
};

/* The request as the service reads it: a header line naming how many bytes of JSON data follow it, then that data —
   the form the reference client writes. The data names the text and, when the request does, the voice; an empty
   voice is left out, which is how the service is told to use the one it started with. */
std::string synthesize_frame(std::string_view text, std::string_view voice) {
    nlohmann::json data = {{"text", text}};
    if (!voice.empty()) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
        data["voice"] = nlohmann::json{{"name", voice}};
    }
    const std::string body = data.dump();
    return nlohmann::json{{"type", "synthesize"}, {"data_length", body.size()}}.dump() + "\n" + body;
}

/* The reference client's describe event: a header line and no data, since the request carries none. */
std::string describe_frame() {
    return nlohmann::json{{"type", "describe"}}.dump() + "\n";
}

/* The frames of one connection, read through a buffer: a header line, then `data_length` bytes of data and
   `payload_length` of payload, each exactly. The cancellation token is looked at before every frame; a read that
   comes back empty is the tick on which it and the deadline are looked at again; the service closing the connection
   is the end of the stream. */
class FrameReader {
public:
    FrameReader(WyomingConnection& connection, Cancel cancel, std::chrono::steady_clock::time_point deadline)
        : connection_(connection),
          cancel_(std::move(cancel)),
          deadline_(deadline) {}

    /* The next event; nullopt at the end of the stream, before any byte of a header. The token is read once per
       frame, first: a service that streams its chunks steadily never hands `fill` an empty read, so without this a
       cancelled synthesis would be read to its audio-stop — the whole note — before anyone noticed. */
    [[nodiscard]] std::expected<std::optional<Event>, std::string> next() {
        if (cancel_.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        auto line = read_line();
        if (!line) return std::unexpected(std::move(line.error()));
        if (!*line) return std::nullopt;
        const auto header = nlohmann::json::parse(std::move(**line), nullptr, /*allow_exceptions=*/false);
        if (header.is_discarded() || !header.is_object()) {
            return std::unexpected("a frame header is not one JSON object");
        }
        const auto type = header.find("type");
        if (type == header.end() || !type->is_string()) {
            return std::unexpected("a frame header names no type");
        }
        Event event;
        event.type = type->get<std::string>();
        if (const auto data = header.find("data"); data != header.end()) {
            if (!data->is_object()) return std::unexpected("a frame's data is not an object");
            event.data = *data;
        }
        auto data_length = length_of(header, "data_length");
        if (!data_length) return std::unexpected(std::move(data_length.error()));
        if (*data_length > 0) {
            auto bytes = read_exact(static_cast<std::size_t>(*data_length));
            if (!bytes) return std::unexpected(std::move(bytes.error()));
            const auto parsed = nlohmann::json::parse(*bytes, nullptr, /*allow_exceptions=*/false);
            if (parsed.is_discarded() || !parsed.is_object()) {
                return std::unexpected("a frame's data is not one JSON object");
            }
            if (!event.data.is_object())
                event.data = parsed;
            else
                event.data.update(parsed);
        }
        auto payload_length = length_of(header, "payload_length");
        if (!payload_length) return std::unexpected(std::move(payload_length.error()));
        if (*payload_length > 0) {
            auto bytes = read_exact(static_cast<std::size_t>(*payload_length));
            if (!bytes) return std::unexpected(std::move(bytes.error()));
            event.payload = std::move(*bytes);
        }
        return event;
    }

    /* Whether the deadline, rather than the service, ended the last failed read. */
    [[nodiscard]] bool timed_out() const noexcept { return timed_out_; }

private:
    /* A frame's byte counts: non-negative integers no larger than what this client reads. */
    [[nodiscard]] static std::expected<std::int64_t, std::string> length_of(const nlohmann::json& header,
                                                                            std::string_view key) {
        const auto found = header.find(key);
        if (found == header.end()) return std::int64_t{0};
        const auto value = core::read_int64(*found);
        /* An unsigned past INT64_MAX is empty here and not the negative a wrapped read would have made of it: the
           count is one this client does not read, as a negative or an oversized one is. */
        if (!value && !found->is_number_unsigned()) {
            return std::unexpected("a frame's byte counts are not integers");
        }
        if (!value || *value < 0 || *value > static_cast<std::int64_t>(kMaxPayloadBytes)) {
            return std::unexpected("a frame names a length this client does not read");
        }
        return *value;
    }

    /* One line of the stream, its newline dropped; nullopt at the end of the stream. */
    [[nodiscard]] std::expected<std::optional<std::string>, std::string> read_line() {
        while (true) {
            const auto newline = buffer_.find('\n', searched_);
            if (newline != std::string::npos) {
                std::string line = buffer_.substr(0, newline);
                buffer_.erase(0, newline + 1);
                searched_ = 0;
                if (line.empty()) return std::unexpected("a frame header is empty");
                return line;
            }
            if (buffer_.size() > kMaxHeaderBytes)
                return std::unexpected("a frame header is longer than this client reads");
            searched_ = buffer_.size();
            auto filled = fill();
            if (!filled) return std::unexpected(std::move(filled.error()));
            if (!*filled) return std::nullopt;
        }
    }

    /* Exactly `size` bytes off the stream; the service closing the connection first is a frame cut short. */
    [[nodiscard]] std::expected<std::string, std::string> read_exact(std::size_t size) {
        while (buffer_.size() < size) {
            auto filled = fill();
            if (!filled) return std::unexpected(std::move(filled.error()));
            if (!*filled) return std::unexpected("the service closed the connection inside a frame");
        }
        std::string bytes = buffer_.substr(0, size);
        buffer_.erase(0, size);
        searched_ = 0;
        return bytes;
    }

    /* More bytes into the buffer: false at the end of the stream. An empty read is the tick on which the
       cancellation token and the deadline are checked — the token is what a shutdown sets, and the deadline is
       looked at here rather than in a socket option so that one number bounds the whole exchange. */
    [[nodiscard]] std::expected<bool, std::string> fill() {
        std::array<char, 4096> chunk{};
        while (true) {
            auto got = connection_.read(chunk.data(), chunk.size());
            if (!got) return std::unexpected("the connection failed while it was read: " + got.error().message);
            if (*got) {
                if (**got == 0) return false;
                buffer_.append(chunk.data(), **got);
                return true;
            }
            if (cancel_.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
            if (std::chrono::steady_clock::now() >= deadline_) {
                timed_out_ = true;
                return std::unexpected("the service did not finish the synthesis within the deadline");
            }
        }
    }

    WyomingConnection& connection_;
    Cancel cancel_;
    std::chrono::steady_clock::time_point deadline_;
    std::string buffer_;
    std::size_t searched_ = 0;
    bool timed_out_ = false;
};

/* The version the service names for its TTS program — the one line of its info that changes when the engine is
   replaced. The reference Piper's is its package version ("2.5.5"); the voices it lists carry none of their own. */
[[nodiscard]] std::expected<std::string, std::string> engine_version_of(const Event& info) {
    if (info.type != "info") return std::unexpected("it answered a '" + info.type + "' event, not its info");
    const auto programs = info.data.find("tts");
    if (programs == info.data.end() || !programs->is_array() || programs->empty()) {
        return std::unexpected("its info names no TTS program");
    }
    const auto& program = programs->front();
    const auto version = program.is_object() ? program.find("version") : program.end();
    if (version == program.end() || !version->is_string() || version->get_ref<const std::string&>().empty()) {
        return std::unexpected("its info names no version for its TTS program");
    }
    return version->get<std::string>();
}

/* The cache's part of a connection: one describe event, one info event back, and the key over the version the
   service named. The reader is the connection's own and goes on to the synthesis, so a byte that arrived with the
   info is not lost. Empty when any of that failed — one `Warn` — and the request goes on uncached: the cache never
   fails a note. */
std::string cache_key_over(WyomingConnection& connection, FrameReader& reader, const media::SpeechRequest& request,
                           std::string_view engine) {
    const auto skipped = [&request](std::string what) {
        tel::Warn("speech: the cache is skipped trace_id={} code={}: {}", request.trace_id,
                  core::Error{core::ErrorCode::tts_cache_error, what}.code_name(), what);
        return std::string{};
    };
    /* The reference client's describe is one header line and no data. The service answers one info event and then
       keeps the connection open: it is read as a frame, not to the end. */
    if (auto written = connection.write(describe_frame()); !written) {
        return skipped("the describe event could not be written: " + written.error().message);
    }
    auto event = reader.next();
    if (!event) return skipped("the service did not answer describe: " + std::move(event.error()));
    if (!*event) return skipped("the service closed the connection before its info");
    auto version = engine_version_of(**event);
    if (!version) return skipped(std::move(version.error()));
    return speech_cache_key(engine, *version, request.voice, request.speed, request.text);
}

/* The audio's shape as the service announces it in audio-start and repeats in every chunk. */
struct AudioFormat {
    std::int32_t rate = 0;
    std::int64_t width = 0;
    std::int64_t channels = 0;

    /* The three fields, each a positive integer — or the reason this client cannot take the frame. */
    [[nodiscard]] static std::expected<AudioFormat, std::string> of(const nlohmann::json& data) {
        const auto field = [&data](const char* name) -> std::expected<std::int64_t, std::string> {
            const auto found = data.find(name);
            if (found == data.end()) return std::unexpected(fmt::format("a frame's {} is not an integer", name));
            const auto value = core::read_int64(*found);
            if (!value && !found->is_number_unsigned()) {
                return std::unexpected(fmt::format("a frame's {} is not an integer", name));
            }
            /* An unsigned past INT64_MAX is carried on as 0, so the sign check below refuses it with the text a
               negative or a zero has, never as a number nobody wrote. */
            return value.value_or(0);
        };
        auto rate = field("rate");
        if (!rate) return std::unexpected(std::move(rate.error()));
        auto width = field("width");
        if (!width) return std::unexpected(std::move(width.error()));
        auto channels = field("channels");
        if (!channels) return std::unexpected(std::move(channels.error()));
        if (*rate <= 0 || *width <= 0 || *channels <= 0)
            return std::unexpected("a frame names no positive audio format");
        return AudioFormat{.rate = static_cast<std::int32_t>(*rate), .width = *width, .channels = *channels};
    }

    /* The one shape this client takes: 16-bit mono, at whatever rate the voice recorded. Resampling is the
       encoder's; a width or a channel count is a conversion this client does not make. */
    [[nodiscard]] bool takable() const noexcept { return width == 2 && channels == 1; }

    [[nodiscard]] bool operator==(const AudioFormat&) const = default;
};

/* The payload bytes — 16-bit samples, least significant byte first as a wave file keeps them — as the encoder takes
   them. */
std::vector<std::int16_t> samples_of(const std::string& pcm) {
    std::vector<std::int16_t> samples;
    samples.reserve(pcm.size() / 2);
    for (std::size_t i = 0; i + 1 < pcm.size(); i += 2) {
        const auto low = static_cast<std::uint8_t>(pcm.at(i));
        const auto high = static_cast<std::uint8_t>(pcm.at(i + 1));
        samples.push_back(static_cast<std::int16_t>(static_cast<std::uint16_t>(low | (std::uint16_t{high} << 8U))));
    }
    return samples;
}

} // namespace

WyomingTtsClient::WyomingTtsClient(WyomingConnectionFactory connections, WyomingTtsOptions options,
                                   std::shared_ptr<core::ITelemetry> telemetry,
                                   std::function<std::chrono::steady_clock::time_point()> clock)
    : connections_(std::move(connections)),
      options_(std::move(options)),
      telemetry_(std::move(telemetry)),
      clock_(std::move(clock)) {
    if (!options_.cache_dir.empty()) {
        cache_ = std::make_unique<SpeechCache>(options_.cache_dir, options_.cache_max_entries, options_.cache_max_bytes,
                                               telemetry_);
    }
}

WyomingTtsClient::~WyomingTtsClient() = default;

aw::tpl::threading::tasks::Task<std::expected<media::SpeechResponse, core::Error>>
WyomingTtsClient::synthesize(media::SpeechRequest request, Cancel cancel) {
    /* The bounds are checked before any connection is opened, and a refusal moves no counter: no request was made. */
    const auto refuse = [&request](std::string what) {
        tel::Error("speech: refusing a request trace_id={} code={}: {}", request.trace_id,
                   core::Error{core::ErrorCode::media_unsupported, what}.code_name(), what);
        return std::unexpected(core::Error{core::ErrorCode::media_unsupported, std::move(what), request.trace_id});
    };
    const auto points = code_points(request.text);
    if (points == 0) co_return refuse("the request carries no text");
    if (points > options_.max_chars) co_return refuse("the request is past the voice.max_chars bound");
    if (!request.voice.empty() && (request.voice.size() > kMaxVoiceBytes || has_control_byte(request.voice))) {
        co_return refuse("the voice name is not one this client sends");
    }
    if (!std::isfinite(request.speed) || request.speed < media::kMinSpeechSpeed ||
        request.speed > media::kMaxSpeechSpeed) {
        co_return refuse("the speed is outside 0.5-2.0");
    }
    if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};

    /* The blocking connection runs on the worker thread; this coroutine is suspended, not the pool. The worker
       answers, and the pool resumes this coroutine — possibly after the client that owns the worker is gone, which
       is why the first thing it reads is the token and nothing of `this`. */
    const auto started = clock_();
    Outcome outcome = co_await worker_.run([this, &request, cancel] { return speak(request, cancel); });
    /* The token outranks whatever the worker answered (docs/EVENT_FLOW.md § 3): a cancel that landed while the last
       frame was read, encoded and kept leaves nothing to count and no note to hand back. */
    if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
    core::TtsStatus status = core::TtsStatus::error;
    if (outcome.result) {
        status = core::TtsStatus::ok;
    } else if (outcome.timed_out) {
        status = core::TtsStatus::timeout;
    }
    if (outcome.from_cache) {
        /* A hit is no request: its one counter moves, and neither the request count nor the latency — there was no
           call to time. */
        telemetry_->tts_cache_hit();
        co_return std::move(*outcome.result);
    }
    telemetry_->tts_request(status);
    telemetry_->observe_tts_latency(clock_() - started);
    if (!outcome.result) co_return std::unexpected(std::move(outcome.result.error()));
    co_return std::move(*outcome.result);
}

WyomingTtsClient::Outcome WyomingTtsClient::speak(const media::SpeechRequest& request, Cancel cancel) const {
    const auto fail = [&request](std::string what) {
        tel::Error("speech: synthesis failed trace_id={} code={}: {}", request.trace_id,
                   core::Error{core::ErrorCode::tts_synthesis_fail, what}.code_name(), what);
        return Outcome{.result = std::unexpected(
                           core::Error{core::ErrorCode::tts_synthesis_fail, std::move(what), request.trace_id})};
    };

    /* One deadline for the whole exchange, the cache's describe round trip included. */
    const auto deadline = std::chrono::steady_clock::now() + options_.deadline;
    auto connection = connections_(options_.endpoint.host(), options_.endpoint.port());
    if (!connection) return fail(fmt::format("no connection to the speech service: {}", connection.error()));

    /* One reader for the whole connection: the cache's describe round trip and the synthesis read the same stream. */
    FrameReader reader(**connection, cancel, deadline);

    /* The cache takes its part first, on the connection that is already open: a hit is the note, and the service is
       asked for nothing more. An empty key is a cache that could not take part — said in one Warn by the lookup — and
       the request goes on exactly as it would without one. */
    std::string key;
    if (cache_) {
        key = cache_key_over(**connection, reader, request, options_.engine);
        if (!key.empty()) {
            if (auto cached = cache_->find(key, request.trace_id)) {
                tel::Debug("speech: a note from the cache trace_id={} bytes={}", request.trace_id, cached->size());
                return Outcome{
                    .result = media::SpeechResponse{.audio = std::move(*cached), .container = std::string{kContainer}},
                    .from_cache = true};
            }
        }
    }

    if (auto written = (*connection)->write(synthesize_frame(request.text, request.voice)); !written) {
        return fail("the connection failed while the request was written: " + written.error().message);
    }

    /* Until the service's audio-stop: one audio-start announcing the shape, then every chunk in that shape. */
    std::string pcm;
    AudioFormat format;
    while (true) {
        auto event = reader.next();
        if (!event) {
            auto outcome = fail(std::move(event.error()));
            outcome.timed_out = reader.timed_out();
            return outcome;
        }
        if (!*event) return fail("the service closed the connection before the audio ended");
        const Event& frame = **event;
        if (frame.type == "error") {
            /* The code is the service's own class name, when it is a plain word; its text is not repeated, since an
               engine may quote what it was asked to say. */
            std::string code = "unspecified";
            if (const auto found = frame.data.find("code");
                found != frame.data.end() && found->is_string() && found->get_ref<const std::string&>().size() <= 64 &&
                std::ranges::all_of(found->get_ref<const std::string&>(), [](char c) {
                    const auto byte = static_cast<unsigned char>(c);
                    return std::isalnum(byte) != 0 || c == '_' || c == '.';
                })) {
                code = found->get<std::string>();
            }
            return fail("the service reported an error (" + code + ")");
        }
        if (frame.type == "audio-stop") {
            if (format.rate == 0) return fail("the service ended the audio before it announced it");
            break;
        }
        if (frame.type != "audio-start" && frame.type != "audio-chunk") {
            return fail("an event this client does not read: " + frame.type);
        }
        auto announced = AudioFormat::of(frame.data);
        if (!announced) return fail(std::move(announced.error()));
        if (format.rate == 0) {
            if (!announced->takable()) {
                return fail(fmt::format(
                    "the service answered audio of a shape this client does not take (width {}, {} channels)",
                    announced->width, announced->channels));
            }
            format = *announced;
        } else if (*announced != format) {
            return fail("the service changed the audio's shape inside one note");
        }
        if (frame.type == "audio-chunk") {
            if (frame.payload.size() % static_cast<std::size_t>(format.width * format.channels) != 0) {
                return fail("a chunk cut a sample in half");
            }
            pcm.append(frame.payload);
        }
    }

    auto ogg = encode_ogg_opus(samples_of(pcm), format.rate, request.speed);
    if (!ogg) return fail("the encoder refused the audio: " + ogg.error());
    if (auto checked = check_ogg_opus(*ogg); !checked) {
        return fail("the encoded container failed its check: " + checked.error());
    }
    /* The sizes are what a log line may say: never the text, never a byte of the audio. */
    tel::Debug("speech: synthesized trace_id={} chars={} rate={} bytes={}", request.trace_id, code_points(request.text),
               format.rate, ogg->size());
    /* Kept for the next request of the same words — unless the cache could not key it, in which case there is
       nothing to keep it under. */
    if (!key.empty()) cache_->put(key, *ogg, request.trace_id);
    return Outcome{.result = media::SpeechResponse{.audio = std::move(*ogg), .container = std::string{kContainer}}};
}

} // namespace aw::smlq_sfw::infra::speech
