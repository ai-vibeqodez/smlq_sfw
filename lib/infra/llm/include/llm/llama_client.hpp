/** @file llama_client.hpp LlamaClient (retry, validation, one streamed attempt), LlamaClientOptions,
    make_chat_completion_body */

#ifndef INFRA_LLM_LLAMA_CLIENT_HPP
#define INFRA_LLM_LLAMA_CLIENT_HPP

/* The llama.cpp adapter behind core::llm::ILLMClient: builds the /v1/chat/completions request with the reply
   JSON Schema, retries transient failures, and turns the envelope into a validated GenerateResponse — or, asked to
   stream, reads the reply as the server writes it and makes one attempt. The transport and the threads it runs on are
   infra/http's (shared with the speech adapter); this file owns the retry policy, the request bodies and the answers,
   and the composition root is the only place that names it. */

#include "core/llm/illm_client.hpp"
#include "http/http_transport.hpp"
#include "http/http_worker.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::llm {

struct LlamaClientOptions {
    std::string endpoint; /* base URL, no trailing slash: "http://llama-server-cpu:6969" */
    std::string model;    /* the model name the server was started with, sent as `model` */
    std::chrono::milliseconds connect_timeout{2000};
    std::chrono::milliseconds total_timeout{45000};
    /* At most two retries, after 250 ms and 1 s (docs/LLM.md § Deadlines and retries). */
    std::array<std::chrono::milliseconds, 2> retry_delays{std::chrono::milliseconds{250},
                                                          std::chrono::milliseconds{1000}};
    std::int32_t max_tokens = 1024;
    double temperature = 0.7;
    double top_p = 0.9;
    /* A streamed reply's three deadlines (docs/LLM.md § Streaming): the first chunk within 30 s, then 20 s of silence
       is a timeout, 120 s in total. Each is longer than the buffered call's one deadline, because the husband is
       watching the text arrive instead of waiting for a whole reply. */
    std::chrono::milliseconds stream_first_chunk_timeout{30000};
    std::chrono::milliseconds stream_idle_timeout{20000};
    std::chrono::milliseconds stream_total_timeout{120000};

    /* The embedding server is a second llama.cpp instance on its own GGUF. `embedding_model` is sent as `model` and
       labels the stored vectors; `embedding_dimension` is what every answer is pinned against. The deadline is short
       on purpose: an embedding is enrichment, and a reply waiting on one is worse than a reply without recall. */
    std::string embedding_endpoint; /* base URL, no trailing slash: "http://llama-embed-cpu:6969" */
    std::string embedding_model;
    std::int32_t embedding_dimension = 768;
    std::chrono::milliseconds embedding_connect_timeout{2000};
    std::chrono::milliseconds embedding_total_timeout{10000};

    /* The reranker is a third llama.cpp instance, on the same candidates, with the embedding call's short deadlines
       and no retry. An empty endpoint is the documented off switch; the caller then never asks. */
    std::string rerank_endpoint; /* base URL, no trailing slash: "http://llama-rerank-cpu:6969" */
    std::string rerank_model;
    std::chrono::milliseconds rerank_connect_timeout{2000};
    std::chrono::milliseconds rerank_total_timeout{10000};
};

class LlamaClient final : public core::llm::ILLMClient {
public:
    /* `transport` is used from the worker's threads only. `concurrency` is the number of simultaneous requests
       and so the number of threads per server: two, the LLM reply contract's cap
       (docs/LLM.md § Deadlines and retries). The embedding server has its own workers, so a stalled embedding
       never takes a reply thread. */
    LlamaClient(std::shared_ptr<http::IHttpTransport> transport, LlamaClientOptions options,
                std::size_t concurrency = 2);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override;
    /* One attempt, without the retry above: a second stream would deliver the text twice. The request's bound narrows
       the stream's total deadline and its output reserve as it narrows a buffered call's; its retry count does not
       apply. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
    generate_streaming(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                       core::llm::delta_fn on_delta) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    rerank(core::llm::RerankRequest request) override;

private:
    std::shared_ptr<http::IHttpTransport> transport_;
    LlamaClientOptions options_;
    http::HttpWorker worker_;
    http::HttpWorker embedding_worker_;
    http::HttpWorker rerank_worker_;
};

/* The request body of one chat completion, as the server receives it. Separate from the client so the schema
   has one owner and a test can compare it to the reply schema of docs/LLM.md § The reply contract. `stream` is the
   same body's one switch: the server answers in server-sent events instead of one envelope. */
[[nodiscard]] std::string make_chat_completion_body(const core::llm::GenerateRequest& request,
                                                    const LlamaClientOptions& options, bool stream = false);

/* The request body of one embedding: the configured model and the one input string. */
[[nodiscard]] std::string make_embedding_body(const core::llm::EmbeddingRequest& request,
                                              const LlamaClientOptions& options);

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_LLAMA_CLIENT_HPP
