/** @file embedding_validator.hpp The private seam for /v1/embeddings: envelope -> EmbeddingResponse, split out so the
    live llama.cpp shapes are pinned without a transport. */

#ifndef INFRA_LLM_EMBEDDING_VALIDATOR_HPP
#define INFRA_LLM_EMBEDDING_VALIDATOR_HPP

/* Private to the LLM adapter, like response_validator.hpp: the embedding server's answer, its own code and its own
   log line, never a reply's. */

#include "core/llm/illm_client.hpp"
#include "core/types.hpp"
#include "http/http_transport.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::llm {

/* Turns a 2xx envelope into the one vector, or an Error logged before return. A non-2xx maps like a completion
   (429 → llm_rate_limited, 408/5xx → llm_unavailable, anything else → llm_invalid_response); a vector whose size is
   not `dimension` is `embedding_dimension_mismatch`, the one code an operator fixes in config; an absent dimension
   accepts the model's own answer. The usage block's prompt tokens are the embedding tokens a provider daily cap uses;
   an absent block is reported as zero with `usage_reported` false. `model` is the resolved provider's configured name, not the field in the response:
   it labels the stored vectors, so a fallback's vectors stay in that provider's space. The input text never appears in
   a log line. */
[[nodiscard]] std::expected<core::llm::EmbeddingResponse, core::Error>
validate_embedding(const http::HttpResponse& response, const core::TraceId& trace_id, const std::string& model,
                   std::optional<std::int32_t> dimension, std::string_view provider);

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_EMBEDDING_VALIDATOR_HPP
