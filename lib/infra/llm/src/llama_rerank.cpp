/** @file llama_rerank.cpp /rerank: the candidate texts and the one finite score per text, on the reranker's own
    worker pool */

#include "llm/llama_client.hpp"

#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;
namespace aw::smlq_sfw::infra::llm {

namespace {

using nlohmann::json;

/* Every refusal is one stable code and one line that names no query and no candidate. */
std::expected<std::vector<float>, core::Error> reject(core::ErrorCode code, const core::TraceId& trace_id,
                                                      std::string what) {
    tel::Error("llm: rejecting rerank trace_id={} code={}: {}", trace_id, core::Error{code, what}.code_name(), what);
    return std::unexpected(core::Error{code, std::move(what), trace_id});
}

std::string make_rerank_body(const core::llm::RerankRequest& request, const LlamaClientOptions& options) {
    return json{{"model", options.rerank_model}, {"query", request.query}, {"documents", request.texts}}.dump();
}

/* The llama.cpp Jina shape: `results` holds one `{index, relevance_score}` per text, possibly sorted; the client
   answers input order, so a tie is broken by the caller's own cosine and message order and never by the server's
   ordering. */
std::expected<std::vector<float>, core::Error> validate_rerank(const http::HttpResponse& response,
                                                               const core::TraceId& trace_id, std::size_t expected) {
    if (auto failure = status_failure(response.status, trace_id)) return std::unexpected(std::move(*failure));
    const auto envelope = json::parse(response.body, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object() || !envelope.contains("results") ||
        !envelope.at("results").is_array()) {
        return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank envelope has no results array");
    }
    const auto& results = envelope.at("results");
    if (results.size() != expected) {
        return reject(core::ErrorCode::llm_invalid_response, trace_id,
                      fmt::format("rerank returned {} scores for {} texts", results.size(), expected));
    }
    std::vector<float> scores(expected, 0.0F);
    std::vector<bool> seen(expected, false);
    for (const auto& item : results) {
        if (!item.is_object() || !item.contains("index") || !item.contains("relevance_score")) {
            return reject(core::ErrorCode::llm_invalid_response, trace_id,
                          "rerank result has no index or relevance_score");
        }
        const auto& index_value = item.at("index");
        std::size_t index = 0;
        if (index_value.is_number_unsigned()) {
            const auto number = index_value.get<std::uint64_t>();
            if (number >= expected)
                return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank result index is out of range");
            index = static_cast<std::size_t>(number);
        } else if (index_value.is_number_integer()) {
            const auto number = index_value.get<std::int64_t>();
            if (number < 0 || std::cmp_greater_equal(number, expected))
                return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank result index is out of range");
            index = static_cast<std::size_t>(number);
        } else {
            return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank result index is not an integer");
        }
        if (seen.at(index))
            return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank returned a duplicate index");
        seen.at(index) = true;
        const auto& score_value = item.at("relevance_score");
        if (!score_value.is_number())
            return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank score is not a number");
        const auto number = score_value.get<double>();
        if (!std::isfinite(number) || number > std::numeric_limits<float>::max() ||
            number < -std::numeric_limits<float>::max()) {
            return reject(core::ErrorCode::llm_invalid_response, trace_id, "rerank score is not a finite float");
        }
        scores.at(index) = static_cast<float>(number);
    }
    tel::Debug("llm: rerank ok trace_id={} count={}", trace_id, scores.size());
    return scores;
}

} // namespace

aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
LlamaClient::rerank(core::llm::RerankRequest request) {
    if (request.texts.empty()) co_return std::vector<float>{};
    if (options_.rerank_endpoint.empty()) {
        tel::Error("llm: rejecting rerank trace_id={}: no rerank endpoint is configured", request.trace_id);
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "rerank endpoint is not configured", request.trace_id});
    }
    const auto body = make_rerank_body(request, options_);
    const auto url = options_.rerank_endpoint + "/rerank";
    auto response = co_await rerank_worker_.run([this, &body, &url, trace = request.trace_id] {
        return transport_->post(http::HttpRequest{.url = url,
                                                  .body = body,
                                                  .content_type = "application/json",
                                                  .headers = {},
                                                  .connect_timeout = options_.rerank_connect_timeout,
                                                  .total_timeout = options_.rerank_total_timeout,
                                                  .trace_id = trace});
    });
    if (!response) {
        if (response.error().code == core::ErrorCode::http_unavailable)
            response.error().code = core::ErrorCode::llm_unavailable;
        else if (response.error().code == core::ErrorCode::http_timeout)
            response.error().code = core::ErrorCode::llm_timeout;
        co_return std::unexpected(std::move(response.error()));
    }
    co_return validate_rerank(*response, request.trace_id, request.texts.size());
}

} // namespace aw::smlq_sfw::infra::llm
