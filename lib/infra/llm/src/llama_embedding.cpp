/** @file llama_embedding.cpp /v1/embeddings: the request body and the one vector's validation */

#include "llm/llama_client.hpp"

#include "embedding_validator.hpp"
#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;
namespace aw::smlq_sfw::infra::llm {

namespace {

/* Every rejection is one stable code and one logged line; the message names what was wrong, never the input. */
std::expected<core::llm::EmbeddingResponse, core::Error> reject(core::ErrorCode code, const core::TraceId& trace_id,
                                                                std::string what) {
    tel::Error("llm: rejecting embedding trace_id={} code={}: {}", trace_id, core::Error{code, what}.code_name(), what);
    return std::unexpected(core::Error{code, std::move(what), trace_id});
}

} // namespace

std::string make_embedding_body(const core::llm::EmbeddingRequest& request, std::string_view model) {
    using nlohmann::json;
    return json{{"model", model}, {"input", request.input}}.dump();
}

std::expected<core::llm::EmbeddingResponse, core::Error>
validate_embedding(const http::HttpResponse& response, const core::TraceId& trace_id, const std::string& model,
                   std::optional<std::int32_t> dimension, std::string_view provider) {
    using nlohmann::json;
    if (auto failure = status_failure(response.status, trace_id, provider)) return std::unexpected(std::move(*failure));
    const auto envelope = json::parse(response.body, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object() || !envelope.contains("data") ||
        !envelope.at("data").is_array() || envelope.at("data").empty() || !envelope.at("data").at(0).is_object()) {
        return reject(core::ErrorCode::llm_invalid_response, trace_id, "embedding envelope has no data[0]");
    }
    const auto& item = envelope.at("data").at(0);
    if (!item.contains("embedding") || !item.at("embedding").is_array()) {
        return reject(core::ErrorCode::llm_invalid_response, trace_id, "embedding data[0] has no vector");
    }
    const auto& values = item.at("embedding");
    /* The dimension is the model's answer, pinned against what this build was configured for: a model swap that
       was not announced in config is a skip, never a comparison between two vector spaces. */
    if (dimension && values.size() != static_cast<std::size_t>(*dimension)) {
        tel::Error("llm: embedding dimension mismatch trace_id={} provider='{}' expected={} got={}", trace_id, provider,
                   *dimension, values.size());
        return std::unexpected(core::Error{core::ErrorCode::embedding_dimension_mismatch,
                                           fmt::format("embedding dimension {} != configured {} for provider '{}'",
                                                       values.size(), *dimension, provider),
                                           trace_id});
    }
    core::llm::EmbeddingResponse out;
    out.model = model;
    if (envelope.contains("usage") && envelope.at("usage").is_object()) {
        out.usage_reported = true;
        out.prompt_tokens = usage_token_count(envelope.at("usage"), "prompt_tokens");
    }
    out.vector.reserve(values.size());
    for (const auto& value : values) {
        /* A NaN or an infinity would poison every cosine it took part in, and an integer past float's range would
           arrive as one; the row is refused instead, which is a visible skip. */
        if (!value.is_number())
            return reject(core::ErrorCode::llm_invalid_response, trace_id, "embedding component is not a number");
        const auto number = value.get<double>();
        if (!std::isfinite(number) || number > std::numeric_limits<float>::max() ||
            number < -std::numeric_limits<float>::max()) {
            return reject(core::ErrorCode::llm_invalid_response, trace_id, "embedding component is not a finite float");
        }
        out.vector.push_back(static_cast<float>(number));
    }
    tel::Debug("llm: embedding ok trace_id={} provider='{}' dimension={}", trace_id, provider, out.vector.size());
    return out;
}

} // namespace aw::smlq_sfw::infra::llm
