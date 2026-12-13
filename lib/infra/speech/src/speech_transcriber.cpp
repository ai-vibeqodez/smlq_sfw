/** @file speech_transcriber.cpp the multipart body, the one retry, the answer's parse, the cache and the counters */

#include "speech/speech_transcriber.hpp"

#include "transcript_cache.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::speech {

namespace {

namespace tasks = aw::tpl::threading::tasks;

/* The mime reaches a header line of the body, so it is used only when it cannot end one: a control byte, a quote or an
   empty value is sent as the generic binary type instead, which a service sniffs from the bytes anyway. */
[[nodiscard]] std::string header_safe_mime(std::string_view mime) {
    const bool usable = !mime.empty() && std::ranges::all_of(mime, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte > 0x20U && byte < 0x7fU && c != '"';
    });
    return usable ? std::string{mime} : "application/octet-stream";
}

/* The part's file name: "voice" and the subtype's alphanumerics, so a service that trusts the extension reads a
   plausible one and nothing from the mime can become a path or a second header. */
[[nodiscard]] std::string part_filename(std::string_view mime) {
    std::string extension;
    if (const auto slash = mime.find('/'); slash != std::string_view::npos) {
        for (const char c : mime.substr(slash + 1)) {
            const auto byte = static_cast<unsigned char>(c);
            if (std::isalnum(byte) != 0) extension.push_back(static_cast<char>(byte));
        }
    }
    if (extension.empty()) extension = "bin";
    return "voice." + extension;
}

/* One multipart/form-data body: the model, the language when the caller named one, and the file. The boundary is the
   note's own digest — sixteen hex digits of a SHA-256, so it appears inside the audio only under a collision — which is
   also why the caller passes the cache key it already has. */
[[nodiscard]] std::string multipart_body(std::string_view boundary, const std::string& model,
                                         const core::media::AudioRequest& request) {
    /* The body copies the note: one full-size download costs twice the cap in RAM while the request is out. */
    /* ponytail: the multipart body copies the note — upgrade path: a curl_mime file part that streams the bytes. */
    std::string body;
    body.reserve(request.bytes.size() + 512);
    const auto field = [&body, boundary](std::string_view name, std::string_view value) {
        body.append("--").append(boundary).append("\r\n");
        body.append("Content-Disposition: form-data; name=\"").append(name).append("\"\r\n\r\n");
        body.append(value).append("\r\n");
    };
    field("model", model);
    if (!request.language.empty()) field("language", request.language);
    body.append("--").append(boundary).append("\r\n");
    body.append(R"(Content-Disposition: form-data; name="file"; filename=")")
        .append(part_filename(request.mime))
        .append("\"\r\n");
    body.append("Content-Type: ").append(header_safe_mime(request.mime)).append("\r\n\r\n");
    body.append(request.bytes).append("\r\n");
    body.append("--").append(boundary).append("--\r\n");
    return body;
}

/* The service's answer: one JSON object with a `text`, and a `language` when it names one — the OpenAI-compatible
   shape. Anything else is a failure, logged once here with the trace and never the body: a reply this client cannot
   read is not a transcript. */
[[nodiscard]] std::expected<core::media::Transcript, core::Error> parse_transcript(const http::HttpResponse& response,
                                                                                   const core::TraceId& trace_id) {
    const auto fail = [&trace_id](std::string what) {
        tel::Error("speech: transcription failed trace_id={} code={}: {}", trace_id,
                   core::Error{core::ErrorCode::transcription_fail, what}.code_name(), what);
        return std::unexpected(core::Error{core::ErrorCode::transcription_fail, std::move(what), trace_id});
    };
    if (response.status < 200 || response.status >= 300) {
        return fail(fmt::format("the speech service answered HTTP {}", response.status));
    }
    const auto answer = nlohmann::json::parse(response.body, nullptr, /*allow_exceptions=*/false);
    if (answer.is_discarded() || !answer.is_object()) return fail("the speech service answered no JSON object");
    const auto text = answer.find("text");
    if (text == answer.end() || !text->is_string()) return fail("the speech service answered no text");
    core::media::Transcript transcript{.text = text->get<std::string>(), .language = {}};
    if (const auto language = answer.find("language"); language != answer.end() && language->is_string()) {
        transcript.language = language->get<std::string>();
    }
    return transcript;
}

/* Transient only, the same rule the LLM client applies: no response because the connection failed, or an HTTP 408, 429
   or 5xx. A timeout is not retried — a second twenty-second wait is a worse answer than the first — and neither is any
   other 4xx, which is a request this client will keep getting wrong. */
[[nodiscard]] bool transient(const std::expected<http::HttpResponse, core::Error>& response) {
    if (!response) return response.error().code == core::ErrorCode::http_unavailable;
    return response->status == 408 || response->status == 429 || response->status >= 500;
}

} // namespace

SpeechTranscriber::SpeechTranscriber(std::shared_ptr<http::IHttpTransport> transport, SpeechTranscriberOptions options,
                                     std::shared_ptr<core::ITelemetry> telemetry,
                                     std::function<std::chrono::steady_clock::time_point()> clock)
    : transport_(std::move(transport)),
      options_(std::move(options)),
      telemetry_(std::move(telemetry)),
      clock_(std::move(clock)),
      cache_(std::make_shared<TranscriptCache>()),
      worker_(1) {}

tasks::Task<std::expected<core::media::Transcript, core::Error>>
SpeechTranscriber::transcribe(core::media::AudioRequest request, aw::tpl::threading::CancellationToken cancel) {
    if (request.bytes.empty()) {
        tel::Error("speech: refusing an empty note trace_id={}", request.trace_id);
        co_return std::unexpected(
            core::Error{core::ErrorCode::transcription_fail, "the note carries no bytes", request.trace_id});
    }
    /* A hit is no request at all, which is why it moves no counter: the cache is the point of the request not being
       made. */
    const auto key = transcript_cache_key(options_.model, request.bytes);
    if (auto cached = cache_->find(key); cached) {
        tel::Debug("speech: transcript from cache trace_id={} chars={}", request.trace_id, cached->text.size());
        co_return std::move(*cached);
    }

    const auto body = multipart_body(key.substr(0, 24), options_.model, request);
    const auto url = options_.endpoint + "/v1/audio/transcriptions";
    const auto content_type = "multipart/form-data; boundary=" + key.substr(0, 24);
    const auto started = clock_();
    std::expected<http::HttpResponse, core::Error> response =
        std::unexpected(core::Error(core::ErrorCode::http_unavailable, "no request was made", request.trace_id));
    for (std::size_t attempt = 0; attempt < kAttempts; ++attempt) {
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        /* The blocking curl runs on the worker thread; this coroutine is suspended, not the pool. */
        response = co_await worker_.run([this, &url, &body, &content_type, trace = request.trace_id] {
            return transport_->post(http::HttpRequest{.url = url,
                                                      .body = body,
                                                      .content_type = content_type,
                                                      .headers = {},
                                                      .connect_timeout = options_.connect_timeout,
                                                      .total_timeout = options_.total_timeout,
                                                      .trace_id = trace});
        });
        if (!transient(response)) break;
        if (attempt + 1 < kAttempts) {
            const auto what = response ? fmt::format("HTTP {}", response->status) : response.error().message;
            tel::Warn("speech: transient failure trace_id={} attempt={} {} — retrying in {}ms", request.trace_id,
                      attempt + 1, what, options_.retry_delay.count());
            co_await tasks::async_sleep(options_.retry_delay, cancel);
        }
    }

    std::expected<core::media::Transcript, core::Error> result =
        std::unexpected(core::Error{core::ErrorCode::transcription_fail, "no answer", request.trace_id});
    auto status = core::TranscriptionStatus::ok;
    if (!response) {
        status = response.error().code == core::ErrorCode::http_timeout ? core::TranscriptionStatus::timeout
                                                                        : core::TranscriptionStatus::error;
        tel::Error("speech: transcription failed trace_id={} code={}: {}", request.trace_id,
                   response.error().code_name(), response.error().message);
        result = std::unexpected(
            core::Error{core::ErrorCode::transcription_fail, response.error().message, request.trace_id});
    } else {
        result = parse_transcript(*response, request.trace_id);
        if (!result) status = core::TranscriptionStatus::error;
    }
    telemetry_->transcription_request(status);
    telemetry_->observe_transcription_latency(clock_() - started);
    if (!result) co_return std::unexpected(std::move(result.error()));

    /* The audio's size is what the entry costs the cache; the text itself is the note's answer and never a log line. */
    cache_->put(key, *result, request.bytes.size());
    tel::Debug("speech: transcribed trace_id={} bytes={} chars={}", request.trace_id, request.bytes.size(),
               result->text.size());
    co_return std::move(*result);
}

} // namespace aw::smlq_sfw::infra::speech
