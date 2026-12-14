/** @file llama_client.cpp the retry loop under the request's bound: connect/408/429/5xx, 250 ms then 1 s; never a
    timeout or a 4xx; and the streamed reply, one attempt */

#include "llm/llama_client.hpp"

#include "completion_stream.hpp"
#include "embedding_validator.hpp"
#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::llm {

namespace {

/* The transport speaks for every client it serves (`http_unavailable`, `http_timeout`); ILLMClient's contract is the
   LLM's own vocabulary, and Brain branches on it — a `tracing_llm_client` that could not name a timeout would journal
   an extraction's deadline as an ordinary failure. The message and the trace are the transport's. */
core::Error as_llm_failure(core::Error error) {
    if (error.code == core::ErrorCode::http_unavailable)
        error.code = core::ErrorCode::llm_unavailable;
    else if (error.code == core::ErrorCode::http_timeout)
        error.code = core::ErrorCode::llm_timeout;
    return error;
}

} // namespace

LlamaClient::LlamaClient(std::shared_ptr<http::IHttpTransport> transport, LlamaClientOptions options,
                         std::size_t concurrency)
    : transport_(std::move(transport)),
      options_(std::move(options)),
      worker_(concurrency),
      embedding_worker_(concurrency),
      rerank_worker_(2) {}

/* One attempt, and the whole of it on a reply worker: the body arrives on that thread and each text delta reaches
   the caller from it, while this coroutine stays suspended at the one await — so the stream is touched from one
   thread at a time and the coroutine frame every reference points into outlives the call. */
aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
LlamaClient::generate_streaming(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                                core::llm::delta_fn on_delta) {
    if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
    const auto body = make_chat_completion_body(request, options_, true);
    const auto url = options_.endpoint + "/v1/chat/completions";
    const auto timeout =
        request.bound ? std::min(request.bound->timeout, options_.stream_total_timeout) : options_.stream_total_timeout;
    CompletionStream stream{request.trace_id, cancel, std::move(on_delta)};
    const auto response = co_await worker_.run([this, &body, &url, timeout, trace = request.trace_id, &stream] {
        return transport_->post_stream(http::HttpRequest{.url = url,
                                                         .body = body,
                                                         .content_type = "application/json",
                                                         .headers = {},
                                                         .connect_timeout = options_.connect_timeout,
                                                         .total_timeout = timeout,
                                                         .first_chunk_timeout = options_.stream_first_chunk_timeout,
                                                         .idle_timeout = options_.stream_idle_timeout,
                                                         .trace_id = trace},
                                       [&stream](std::string_view bytes) { return stream.feed(bytes); });
    });
    co_return stream.finish(response);
}

/* One attempt, on the embedding server's own threads: a slow or dead embedding server must never take a reply
   worker, and waiting out a retry in the background is worth less than the next message's embedding. */
aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
LlamaClient::embed(core::llm::EmbeddingRequest request) {
    if (request.input.empty()) {
        tel::Error("llm: rejecting embedding trace_id={}: empty input", request.trace_id);
        co_return std::unexpected(
            core::Error(core::ErrorCode::llm_invalid_response, "embedding input is empty", request.trace_id));
    }
    const auto body = make_embedding_body(request, options_);
    const auto url = options_.embedding_endpoint + "/v1/embeddings";
    /* The blocking curl runs on an embedding worker thread; this coroutine is suspended, not the pool. */
    auto response = co_await embedding_worker_.run([this, &body, &url, trace = request.trace_id] {
        return transport_->post(http::HttpRequest{.url = url,
                                                  .body = body,
                                                  .content_type = "application/json",
                                                  .headers = {},
                                                  .connect_timeout = options_.embedding_connect_timeout,
                                                  .total_timeout = options_.embedding_total_timeout,
                                                  .trace_id = trace});
    });
    if (!response) co_return std::unexpected(as_llm_failure(std::move(response.error())));
    co_return validate_embedding(*response, request.trace_id, options_.embedding_model, options_.embedding_dimension);
}

aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
LlamaClient::generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) {
    /* The body is built once: every retry sends the same bytes. */
    const auto body = make_chat_completion_body(request, options_);
    const auto url = options_.endpoint + "/v1/chat/completions";
    /* The caller's bound narrows the configured policy, never widens it: at most the configured retries, each after
       its own configured delay. An extraction is one retry and a 10 s deadline; the reply keeps both retry delays. */
    const auto timeout = request.bound ? request.bound->timeout : options_.total_timeout;
    const auto retries = request.bound ? std::min(request.bound->retries, std::size(options_.retry_delays))
                                       : std::size(options_.retry_delays);
    std::expected<http::HttpResponse, core::Error> response =
        std::unexpected(core::Error(core::ErrorCode::llm_unavailable, "no request was made", request.trace_id));
    for (std::size_t attempt = 0; attempt <= retries; ++attempt) {
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        /* The blocking curl runs on a worker thread; this coroutine is suspended, not the pool. */
        response = co_await worker_.run([this, &body, &url, timeout, trace = request.trace_id] {
            return transport_->post(http::HttpRequest{.url = url,
                                                      .body = body,
                                                      .content_type = "application/json",
                                                      .headers = {},
                                                      .connect_timeout = options_.connect_timeout,
                                                      .total_timeout = timeout,
                                                      .trace_id = trace});
        });
        /* Transient only: no response at all because the connection failed (reset, refused, DNS — the transport says
           http_unavailable), or an HTTP 408, 429 or 5xx. A timeout is not retried — a second 45-second wait is a worse
           answer than the first — and no 4xx other than 408/429 ever is: a bad request is the client's bug, and
           repeating it is not a fix. */
        const bool transient = response
                                   ? (response->status == 408 || response->status == 429 || response->status >= 500)
                                   : response.error().code == core::ErrorCode::http_unavailable;
        if (!transient) break;
        if (attempt < retries) {
            const auto what = response ? fmt::format("HTTP {}", response->status) : response.error().message;
            tel::Warn("llm: transient failure trace_id={} attempt={} {} — retrying in {}ms", request.trace_id,
                      attempt + 1, what, options_.retry_delays.at(attempt).count());
            /* Cancellation during the backoff throws OperationCanceledException: the runner's normal shutdown path. */
            co_await aw::tpl::threading::tasks::async_sleep(options_.retry_delays.at(attempt), cancel);
        }
    }
    if (!response) co_return std::unexpected(as_llm_failure(std::move(response.error())));
    /* Both schema answers are one JSON object the caller parses; only the reply is validated here. */
    if (request.response_schema != core::llm::ResponseSchema::reply)
        co_return validate_schema_completion(*response, request.trace_id);
    co_return validate_completion(*response, request.trace_id);
}

} // namespace aw::smlq_sfw::infra::llm
