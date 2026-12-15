/** @file llama_client.cpp the provider fallthrough both chat calls share: one ordered list, the per-provider retry
    policy, the streamed reply's one attempt, and the stream's provider fallthrough only before its first text */

#include "llm/llama_client.hpp"

#include "completion_stream.hpp"
#include "embedding_validator.hpp"
#include "provider_fallthrough.hpp"
#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

/* Empty is the local llama.cpp case: no Authorization line at all. A non-empty key is formatted here, at the one
   handover to the transport, and never reaches a log, a metric or an error message. */
std::vector<std::string> authorization_headers(const ProviderOptions& provider) {
    if (provider.api_key.empty()) return {};
    return {fmt::format("Authorization: Bearer {}", provider.api_key.view())};
}

} // namespace

LlamaClient::LlamaClient(std::shared_ptr<http::IHttpTransport> transport, LlamaClientOptions options,
                         std::size_t concurrency, std::shared_ptr<core::ITelemetry> telemetry,
                         std::shared_ptr<core::IMemoryStore> memory,
                         std::function<std::chrono::system_clock::time_point()> now)
    : transport_(std::move(transport)),
      telemetry_(std::move(telemetry)),
      memory_(std::move(memory)),
      options_(std::move(options)),
      now_(now ? std::move(now) : [] { return std::chrono::system_clock::now(); }),
      worker_(concurrency),
      embedding_worker_(concurrency),
      rerank_worker_(2) {}

/* A stream is one attempt per provider, and the fallthrough is used only while no text has been handed to the caller.
   A second stream after a piece would deliver the text twice, so the stream's own no-retry rule holds per provider;
   the provider list still lets a first provider that never answered be left behind. */
aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
LlamaClient::generate_streaming(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                                core::llm::delta_fn on_delta) {
    if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
    auto attempt = [this, &request, cancel, &on_delta](const ProviderOptions& provider) {
        return try_stream(&provider, &request, cancel, on_delta);
    };
    const ProviderUsageContext usage{memory_, utc_day(now_())};
    co_return co_await run_provider_fallthrough<std::string>(std::span<const ProviderOptions>{options_.providers},
                                                             telemetry_, request.trace_id, "chat", usage, attempt);
}

aw::tpl::threading::tasks::Task<LlamaClient::Attempt<std::string>>
LlamaClient::try_stream(const ProviderOptions* provider, const core::llm::GenerateRequest* request,
                        aw::tpl::threading::CancellationToken cancel, core::llm::delta_fn on_delta) {
    const auto body = make_chat_completion_body(*request, options_, provider->model, true);
    const auto url = provider->endpoint + "/v1/chat/completions";
    const auto stream_total = std::max(options_.stream_total_timeout, options_.min_timeout);
    const auto timeout =
        std::max(request->bound ? std::min(request->bound->timeout, stream_total) : stream_total, options_.min_timeout);
    const auto first_chunk = std::max(options_.stream_first_chunk_timeout, options_.min_timeout);
    CompletionStream stream{request->trace_id, cancel, on_delta, provider->name};
    const auto response =
        co_await worker_.run([this, &body, &url, timeout, first_chunk, trace = request->trace_id, provider, &stream] {
            return transport_->post_stream(http::HttpRequest{.url = url,
                                                             .body = body,
                                                             .content_type = "application/json",
                                                             .headers = authorization_headers(*provider),
                                                             .connect_timeout = options_.connect_timeout,
                                                             .total_timeout = timeout,
                                                             .first_chunk_timeout = first_chunk,
                                                             .idle_timeout = options_.stream_idle_timeout,
                                                             .trace_id = trace},
                                           [&stream](std::string_view bytes) { return stream.feed(bytes); });
        });
    auto result = stream.finish(response);
    const bool may_fallthrough = !result && !stream.delivered_text() && provider_fallthrough_error(result.error().code);
    Attempt<std::string> answer;
    answer.outcome = std::move(result);
    answer.may_fallthrough = may_fallthrough;
    answer.usage.prompt_tokens = stream.prompt_tokens();
    answer.usage.completion_tokens = stream.completion_tokens();
    answer.usage_reported = stream.usage_reported();
    co_return answer;
}

/* One attempt sequence per provider, on the embedding server's own threads: a slow or dead embedding server must never
   take a reply worker, and a retry is worth less than the next message's embedding, so each provider is tried once.
   Validation labels the vector with the provider that answered, which is what keeps a fallback's space separate. */
aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
LlamaClient::embed(core::llm::EmbeddingRequest request) {
    if (request.input.empty()) {
        aw::smlq_sfw::telemetry::Error("llm: rejecting embedding trace_id={}: empty input", request.trace_id);
        co_return std::unexpected(
            core::Error(core::ErrorCode::llm_invalid_response, "embedding input is empty", request.trace_id));
    }
    auto attempt = [this, &request](const ProviderOptions& provider) { return try_embed(&provider, &request); };
    const ProviderUsageContext usage{memory_, utc_day(now_())};
    co_return co_await run_provider_fallthrough<core::llm::EmbeddingResponse>(
        std::span<const ProviderOptions>{options_.embedding_providers}, telemetry_, request.trace_id, "embedding",
        usage, attempt);
}

aw::tpl::threading::tasks::Task<LlamaClient::Attempt<core::llm::EmbeddingResponse>>
LlamaClient::try_embed(const ProviderOptions* provider, const core::llm::EmbeddingRequest* request) {
    const auto body = make_embedding_body(*request, provider->model);
    const auto url = provider->endpoint + "/v1/embeddings";
    /* The blocking curl runs on an embedding worker thread; this coroutine is suspended, not the pool. */
    auto response = co_await embedding_worker_.run([this, &body, &url, trace = request->trace_id, provider] {
        return transport_->post(http::HttpRequest{.url = url,
                                                  .body = body,
                                                  .content_type = "application/json",
                                                  .headers = authorization_headers(*provider),
                                                  .connect_timeout = options_.embedding_connect_timeout,
                                                  .total_timeout = options_.embedding_total_timeout,
                                                  .trace_id = trace});
    });
    std::expected<core::llm::EmbeddingResponse, core::Error> outcome =
        response
            ? validate_embedding(*response, request->trace_id, provider->model, provider->dimension, provider->name)
            : std::unexpected(as_llm_failure(std::move(response.error())));
    const bool may_fallthrough = !outcome && provider_fallthrough_error(outcome.error().code);
    Attempt<core::llm::EmbeddingResponse> answer;
    if (outcome) {
        answer.usage.embedding_tokens = outcome->prompt_tokens;
        answer.usage_reported = outcome->usage_reported;
    }
    answer.outcome = std::move(outcome);
    answer.may_fallthrough = may_fallthrough;
    co_return answer;
}

/* One attempt sequence per provider: the body is built once for every retry of that provider, and a timeout or a
   terminal status leaves the provider without a retry. When the retries are spent, a retryable failure hands the
   same request to the next provider. */
aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
LlamaClient::generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) {
    auto attempt = [this, &request, cancel](const ProviderOptions& provider) {
        return try_generate(&provider, &request, cancel);
    };
    const ProviderUsageContext usage{memory_, utc_day(now_())};
    co_return co_await run_provider_fallthrough<core::llm::GenerateResponse>(
        std::span<const ProviderOptions>{options_.providers}, telemetry_, request.trace_id, "chat", usage, attempt);
}

aw::tpl::threading::tasks::Task<LlamaClient::Attempt<core::llm::GenerateResponse>>
LlamaClient::try_generate(const ProviderOptions* provider, const core::llm::GenerateRequest* request,
                          aw::tpl::threading::CancellationToken cancel) {
    const auto body = make_chat_completion_body(*request, options_, provider->model);
    const auto url = provider->endpoint + "/v1/chat/completions";
    const auto timeout =
        std::max(request->bound ? request->bound->timeout : options_.total_timeout, options_.min_timeout);
    const auto retries = request->bound ? std::min(request->bound->retries, std::size(options_.retry_delays))
                                        : std::size(options_.retry_delays);
    std::expected<http::HttpResponse, core::Error> response =
        std::unexpected(core::Error(core::ErrorCode::llm_unavailable, "no request was made", request->trace_id));
    for (std::size_t retrial = 0; retrial <= retries; ++retrial) {
        if (cancel.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
        /* The blocking curl runs on a worker thread; this coroutine is suspended, not the pool. */
        response = co_await worker_.run([this, &body, &url, timeout, trace = request->trace_id, provider] {
            return transport_->post(http::HttpRequest{.url = url,
                                                      .body = body,
                                                      .content_type = "application/json",
                                                      .headers = authorization_headers(*provider),
                                                      .connect_timeout = options_.connect_timeout,
                                                      .total_timeout = timeout,
                                                      .trace_id = trace});
        });
        /* Transient only: no response at all because the connection failed (reset, refused, DNS — the transport says
           http_unavailable), or an HTTP 408, 429 or 5xx. A timeout is not retried — a second 45-second wait is a worse
           answer than the first — and no other 4xx than 402/408/429 ever is. */
        const bool transient = response
                                   ? (response->status == 408 || response->status == 429 || response->status >= 500)
                                   : response.error().code == core::ErrorCode::http_unavailable;
        if (!transient) break;
        if (retrial < retries) {
            const auto what = response ? fmt::format("HTTP {}", response->status) : response.error().message;
            aw::smlq_sfw::telemetry::Warn(
                "llm: transient failure trace_id={} provider='{}' attempt={} {} — retrying in {}ms", request->trace_id,
                provider->name, retrial + 1, what, options_.retry_delays.at(retrial).count());
            /* Cancellation during the backoff throws OperationCanceledException: the runner's normal shutdown. */
            co_await aw::tpl::threading::tasks::async_sleep(options_.retry_delays.at(retrial), cancel);
        }
    }
    std::expected<core::llm::GenerateResponse, core::Error> outcome;
    if (!response) {
        outcome = std::unexpected(as_llm_failure(std::move(response.error())));
    } else if (request->response_schema != core::llm::ResponseSchema::reply) {
        outcome = validate_schema_completion(*response, request->trace_id, provider->name);
    } else {
        outcome = validate_completion(*response, request->trace_id, provider->name, request->tools);
    }
    const bool may_fallthrough = !outcome && provider_fallthrough_error(outcome.error().code);
    Attempt<core::llm::GenerateResponse> answer;
    if (outcome) {
        answer.usage.prompt_tokens = outcome->prompt_tokens;
        answer.usage.completion_tokens = outcome->completion_tokens;
        answer.usage_reported = outcome->usage_reported;
    }
    answer.outcome = std::move(outcome);
    answer.may_fallthrough = may_fallthrough;
    co_return answer;
}

} // namespace aw::smlq_sfw::infra::llm
