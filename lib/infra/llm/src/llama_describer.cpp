/** @file llama_describer.cpp the image part (base64 data URI), the one retry, the answer's parse and cut, the cache
    and the counters */

#include "llm/llama_describer.hpp"

#include "description_cache.hpp"
#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::llm {

namespace {

namespace tasks = aw::tpl::threading::tasks;

constexpr std::string_view kPromptDefault =
    "Describe what this image shows in plain, factual prose: the subjects, the setting, any visible text. Do not "
    "guess beyond what is visible.";

/* The prompt one request carries: the configured one, or the adapter's own. The cache key is taken from the same
   call, so the body and the key can never disagree about which prompt produced an answer. */
[[nodiscard]] std::string describer_prompt(const LlamaDescriberOptions& options) {
    return options.prompt.empty() ? std::string{kPromptDefault} : options.prompt;
}

/* The standard alphabet, padded, as RFC 4648 § 4 spells it: the form `data:<mime>;base64,<text>` carries. The bytes
   are the image's; the mime is the caller's, and a mime that could end a header line is replaced by the generic type
   as the transcriber does — nothing from the message becomes a second header. */
[[nodiscard]] std::string base64(std::string_view bytes) {
    constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto byte_at = [bytes](std::size_t at) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(at)));
    };
    const auto letter = [&kAlphabet](std::uint32_t six) { return kAlphabet.at(six); };
    std::string text;
    text.reserve(((bytes.size() + 2) / 3) * 4);
    std::size_t at = 0;
    while (at + 3 <= bytes.size()) {
        const auto word = (byte_at(at) << 16U) | (byte_at(at + 1) << 8U) | byte_at(at + 2);
        text.push_back(letter((word >> 18U) & 0x3fU));
        text.push_back(letter((word >> 12U) & 0x3fU));
        text.push_back(letter((word >> 6U) & 0x3fU));
        text.push_back(letter(word & 0x3fU));
        at += 3;
    }
    const auto rest = bytes.size() - at;
    if (rest == 1) {
        const auto word = byte_at(at) << 16U;
        text.push_back(letter((word >> 18U) & 0x3fU));
        text.push_back(letter((word >> 12U) & 0x3fU));
        text.append("==");
    } else if (rest == 2) {
        const auto word = (byte_at(at) << 16U) | (byte_at(at + 1) << 8U);
        text.push_back(letter((word >> 18U) & 0x3fU));
        text.push_back(letter((word >> 12U) & 0x3fU));
        text.push_back(letter((word >> 6U) & 0x3fU));
        text.push_back('=');
    }
    return text;
}

/* A continuation byte is `10xxxxxx`: walking back over them lands on the start of the code point the cut fell
   inside. */
[[nodiscard]] bool is_continuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xc0U) == 0x80U;
}

/* The mime reaches a data URI the model server parses, so it is used only when it cannot confuse one: a control
   byte, a quote, a comma or a semicolon is sent as the generic binary type instead, which the server sniffs from the
   bytes anyway. */
[[nodiscard]] std::string uri_safe_mime(std::string_view mime) {
    const bool usable = !mime.empty() && std::ranges::all_of(mime, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte > 0x20U && byte < 0x7fU && c != '"' && c != ',' && c != ';';
    });
    return usable ? std::string{mime} : "application/octet-stream";
}

} // namespace

std::string truncate_at_code_point(std::string_view text, std::uint32_t max_chars) {
    std::size_t chars = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        if (!is_continuation(text.at(at))) {
            if (chars == max_chars) break;
            ++chars;
        }
        ++at;
    }
    return std::string{text.substr(0, at)};
}

std::string make_image_description_body(const core::media::ImageRequest& request,
                                        const LlamaDescriberOptions& options) {
    using nlohmann::json;
    const auto prompt = describer_prompt(options);
    const auto uri = fmt::format("data:{};base64,{}", uri_safe_mime(request.mime), base64(request.bytes));
    json content = json::array();
    content.push_back({{"type", "text"}, {"text", prompt}});
    content.push_back({{"type", "image_url"}, {"image_url", {{"url", uri}}}});
    return json{{"model", options.model},
                {"messages", json::array({json{{"role", "user"}, {"content", std::move(content)}}})},
                {"temperature", options.temperature},
                {"max_tokens", options.max_tokens},
                {"stream", false}}
        .dump();
}

LlamaDescriber::LlamaDescriber(std::shared_ptr<http::IHttpTransport> transport, LlamaDescriberOptions options,
                               std::shared_ptr<core::ITelemetry> telemetry,
                               std::function<std::chrono::steady_clock::time_point()> clock)
    : transport_(std::move(transport)),
      options_(std::move(options)),
      telemetry_(std::move(telemetry)),
      clock_(std::move(clock)),
      cache_(std::make_shared<DescriptionCache>()),
      worker_(1) {}

namespace {

/* Transient only, the same rule the LLM client and the transcriber apply: no response because the connection
   failed, or an HTTP 408, 429 or 5xx. A timeout is not retried, and neither is any other 4xx. */
[[nodiscard]] bool transient(const std::expected<http::HttpResponse, core::Error>& response) {
    if (!response) return response.error().code == core::ErrorCode::http_unavailable;
    return response->status == 408 || response->status == 429 || response->status >= 500;
}

/* The reply's own validator reads the envelope; its LLM codes are remapped to the one the describer answers with,
   because a failed description is one failure to the handler, whatever the server said. The validator has already
   logged the cause with the trace. */
std::expected<std::string, core::Error> description_text(const http::HttpResponse& response,
                                                         const core::TraceId& trace_id) {
    auto turn = validate_completion(response, trace_id);
    if (!turn) return std::unexpected(core::Error{core::ErrorCode::vision_fail, turn.error().message, trace_id});
    return std::move(turn->reply);
}

} // namespace

tasks::Task<std::expected<core::media::ImageDescription, core::Error>>
LlamaDescriber::describe(core::media::ImageRequest request, aw::tpl::threading::CancellationToken cancel) {
    /* An image with no bytes, or one whose type is unknown, is refused before any request: nothing can be sent that
       the projector could read. The refusal is the input's, so it is `media_unsupported` and moves no counter. */
    if (request.bytes.empty()) {
        tel::Error("llm: refusing an empty image trace_id={}", request.trace_id);
        co_return std::unexpected(
            core::Error{core::ErrorCode::media_unsupported, "the image carries no bytes", request.trace_id});
    }
    /* A hit is no request at all, which is why it moves no counter: the cache is the point of the request not being
       made. The prompt the body carries is the prompt the key is hashed with, so a changed prompt is a miss. */
    const auto key = description_cache_key(options_.model, describer_prompt(options_), request.bytes);
    if (auto cached = cache_->find(key); cached) {
        tel::Debug("llm: description from cache trace_id={} chars={}", request.trace_id, cached->text.size());
        co_return std::move(*cached);
    }

    const auto body = make_image_description_body(request, options_);
    const auto url = options_.endpoint + "/v1/chat/completions";
    const auto started = clock_();
    std::expected<http::HttpResponse, core::Error> response =
        std::unexpected(core::Error(core::ErrorCode::http_unavailable, "no request was made", request.trace_id));
    for (std::size_t attempt = 0; attempt < kAttempts; ++attempt) {
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        /* The blocking curl runs on the worker thread; this coroutine is suspended, not the pool. */
        response = co_await worker_.run([this, &url, &body, trace = request.trace_id] {
            return transport_->post(http::HttpRequest{.url = url,
                                                      .body = body,
                                                      .content_type = "application/json",
                                                      .headers = {},
                                                      .connect_timeout = options_.connect_timeout,
                                                      .total_timeout = options_.total_timeout,
                                                      .trace_id = trace});
        });
        if (!transient(response)) break;
        if (attempt + 1 < kAttempts) {
            const auto what = response ? fmt::format("HTTP {}", response->status) : response.error().message;
            tel::Warn("llm: transient failure describing an image trace_id={} attempt={} {} — retrying in {}ms",
                      request.trace_id, attempt + 1, what, options_.retry_delay.count());
            co_await tasks::async_sleep(options_.retry_delay, cancel);
        }
    }

    std::expected<std::string, core::Error> text =
        std::unexpected(core::Error{core::ErrorCode::vision_fail, "no answer", request.trace_id});
    auto status = core::VisionStatus::ok;
    if (!response) {
        status = response.error().code == core::ErrorCode::http_timeout ? core::VisionStatus::timeout
                                                                        : core::VisionStatus::error;
        tel::Error("llm: description failed trace_id={} code={}: {}", request.trace_id, response.error().code_name(),
                   response.error().message);
        text = std::unexpected(core::Error{core::ErrorCode::vision_fail, response.error().message, request.trace_id});
    } else {
        text = description_text(*response, request.trace_id);
        if (!text) status = core::VisionStatus::error;
    }
    telemetry_->vision_request(status);
    telemetry_->observe_vision_latency(clock_() - started);
    if (!text) co_return std::unexpected(std::move(text.error()));

    /* The last place the bound can be: the adapter, before the text is anyone's prompt. A code-point boundary, so a
       cut never leaves half a character at the end. */
    core::media::ImageDescription description{.text = truncate_at_code_point(*text, options_.description_max_chars)};
    /* The image's size is what the entry costs the cache; the text itself is the image's answer and never a log line. */
    cache_->put(key, description, request.bytes.size());
    tel::Debug("llm: described an image trace_id={} bytes={} chars={}", request.trace_id, request.bytes.size(),
               description.text.size());
    co_return description;
}

} // namespace aw::smlq_sfw::infra::llm
