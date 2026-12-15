/** @file llama_client.hpp LlamaClient (ordered providers, retry, validation, one streamed attempt), LlamaClientOptions,
    make_chat_completion_body */

#ifndef INFRA_LLM_LLAMA_CLIENT_HPP
#define INFRA_LLM_LLAMA_CLIENT_HPP

/* The llama.cpp adapter behind core::llm::ILLMClient: walks the ordered provider lists, builds the
   /v1/chat/completions request with the reply JSON Schema, retries transient failures, and turns the envelope into a
   validated GenerateResponse — or, asked to stream, reads the reply as the server writes it and makes one attempt per
   provider, falling through only before the first text. The transport and the threads it runs on are infra/http's
   (shared with the speech adapter); this file owns the priority order, the retry policy, the request bodies and the
   answers, and the composition root is the only place that names it. */

#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "http/http_transport.hpp"
#include "http/http_worker.hpp"
#include "platform/secret_string.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::llm {

/* One endpoint the client may try for a chat completion or an embedding. The config's ProviderConfig becomes this at
   the composition root: its api_key string is handed over here as the move-only owner that wipes it when the client
   dies. `dimension` is an embedding provider's pin; absent accepts the model's own answer. */
struct ProviderOptions {
    std::string name;
    std::string endpoint; /* base URL, no trailing slash */
    platform::SecretString api_key;
    std::string model;
    std::optional<std::int32_t> dimension;
    /* The provider's optional daily budget, in the same units the config documents. A zero rate means no cost is
       estimated; a cap of zero is already reached. */
    std::optional<std::int64_t> daily_token_cap = std::nullopt;
    std::optional<std::int64_t> daily_cost_micros = std::nullopt;
    std::optional<std::int64_t> input_cost_micros_per_mtok = std::nullopt;
    std::optional<std::int64_t> output_cost_micros_per_mtok = std::nullopt;
};

struct LlamaClientOptions {
    /* Index order is priority. The client tries these in order for a chat completion or an embedding; the config's
       validation makes both non-empty and at most eight entries. */
    std::vector<ProviderOptions> providers;
    std::vector<ProviderOptions> embedding_providers;
    std::chrono::milliseconds connect_timeout{2000};
    std::chrono::milliseconds total_timeout{45000};
    /* A lower bound for every chat/decode attempt; 0 leaves every per-call bound as written. Dev-only cold-start
       relief for a local server being loaded behind llama-swap. */
    std::chrono::milliseconds min_timeout{0};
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

    /* The embedding provider's own deadlines. They are short on purpose: an embedding is enrichment, and a reply
       waiting on one is worse than a reply without recall. */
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
       (docs/LLM.md § Deadlines and retries). The embedding providers have their own workers, so a stalled embedding
       never takes a reply thread. `telemetry` receives one provider outcome per reached entry; a test that passes none
       still gets the client's fallthrough. `memory` holds the daily provider counters and `now` is the UTC clock the
       cap day is read from; a test injects both, while the composition root passes its store and the system clock. */
    LlamaClient(std::shared_ptr<http::IHttpTransport> transport, LlamaClientOptions options,
                std::size_t concurrency = 2, std::shared_ptr<core::ITelemetry> telemetry = {},
                std::shared_ptr<core::IMemoryStore> memory = {},
                std::function<std::chrono::system_clock::time_point()> now = {});

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::GenerateResponse, core::Error>>
    generate(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel) override;
    /* One attempt per provider, without the retry above: a second stream after text would deliver it twice. The
       stream leaves a provider that failed before its first delta for the next; the request's bound narrows the
       stream's total deadline and its output reserve as it narrows a buffered call's, and its retry count does not
       apply. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
    generate_streaming(core::llm::GenerateRequest request, aw::tpl::threading::CancellationToken cancel,
                       core::llm::delta_fn on_delta) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::llm::EmbeddingResponse, core::Error>>
    embed(core::llm::EmbeddingRequest request) override;
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    rerank(core::llm::RerankRequest request) override;

private:
    /* One provider's attempt after its own retry policy, and whether the shared fallthrough loop may move on. The
       attempt runs as a member coroutine with pointers to the outer frame's request and the stable provider entry;
       the synchronous lambda the loop stores does not outlive that frame. */
    template <typename Result>
    struct Attempt {
        std::expected<Result, core::Error> outcome;
        bool may_fallthrough = false;
        core::ProviderUsage usage;
        bool usage_reported = false;
    };
    [[nodiscard]] aw::tpl::threading::tasks::Task<Attempt<std::string>>
    try_stream(const ProviderOptions* provider, const core::llm::GenerateRequest* request,
               aw::tpl::threading::CancellationToken cancel, core::llm::delta_fn on_delta);
    [[nodiscard]] aw::tpl::threading::tasks::Task<Attempt<core::llm::EmbeddingResponse>>
    try_embed(const ProviderOptions* provider, const core::llm::EmbeddingRequest* request);
    [[nodiscard]] aw::tpl::threading::tasks::Task<Attempt<core::llm::GenerateResponse>>
    try_generate(const ProviderOptions* provider, const core::llm::GenerateRequest* request,
                 aw::tpl::threading::CancellationToken cancel);

    std::shared_ptr<http::IHttpTransport> transport_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::shared_ptr<core::IMemoryStore> memory_;
    LlamaClientOptions options_;
    std::function<std::chrono::system_clock::time_point()> now_;
    http::HttpWorker worker_;
    http::HttpWorker embedding_worker_;
    http::HttpWorker rerank_worker_;
};

/* The request body of one chat completion, as the server receives it. Separate from the client so the schema
   has one owner and a test can compare it to the reply schema of docs/LLM.md § The reply contract. `stream` is the
   same body's one switch: the server answers in server-sent events instead of one envelope. */
[[nodiscard]] std::string make_chat_completion_body(const core::llm::GenerateRequest& request,
                                                    const LlamaClientOptions& options, std::string_view model,
                                                    bool stream = false);

/* The request body of one embedding: the resolved provider's model and the one input string. */
[[nodiscard]] std::string make_embedding_body(const core::llm::EmbeddingRequest& request, std::string_view model);

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_LLAMA_CLIENT_HPP
