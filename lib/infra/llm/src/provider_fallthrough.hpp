/** @file provider_fallthrough.hpp The one ordered-provider loop both chat and embeddings share: try index 0, move on
    while the failing attempt is retryable, and report one provider outcome per attempt sequence */

#ifndef INFRA_LLM_PROVIDER_FALLTHROUGH_HPP
#define INFRA_LLM_PROVIDER_FALLTHROUGH_HPP

/* The loop is deliberately free of a chat/embedding branch: an attempt owns its request, deadlines and validation and
   answers the one error it reached plus whether a later provider is worth trying. The loop owns priority order, the
   fallthrough decision and the provider labels; it never sees a request body, an api key or a response. */

#include "llm/llama_client.hpp"

#include "core/telemetry/labels.hpp"
#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <expected>
#include <iterator>
#include <span>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::llm {

namespace tel = aw::smlq_sfw::telemetry;

/* A status that leaves another provider worth trying: the quota, rate-limit, transient-server and deadline codes.
   A malformed 200 envelope or a 4xx other than 402/408/429 is llm_invalid_response and terminal — the provider
   answered, and masking that answer behind a fallback would hide a configuration or protocol fault. */
[[nodiscard]] inline bool provider_fallthrough_error(core::ErrorCode code) noexcept {
    return code == core::ErrorCode::llm_unavailable || code == core::ErrorCode::llm_rate_limited ||
           code == core::ErrorCode::llm_timeout || code == core::ErrorCode::llm_stream_timeout;
}

/* Tries each provider in order. Each attempt answers an `outcome` and whether `may_fallthrough` is true — false for a
   terminal status or a stream that already handed text to the caller. Success, a terminal failure, or a final provider
   ends the loop; a retryable failure with a later provider records `fallthrough` and continues. A success records `ok`;
   a failure that stops records `error`. The provider label is the configured name, never the endpoint, key or a model's
   answer. */
template <typename Result, typename Attempt>
aw::tpl::threading::tasks::Task<std::expected<Result, core::Error>>
run_provider_fallthrough(std::span<const ProviderOptions> providers, std::shared_ptr<core::ITelemetry> telemetry,
                         core::TraceId trace_id, std::string_view kind, Attempt attempt) {
    if (providers.empty()) {
        tel::Error("llm: no {} provider is configured trace_id={}", kind, trace_id);
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "no model provider is configured", trace_id});
    }
    for (auto current = providers.begin(); current != providers.end(); ++current) {
        const auto& provider = *current;
        auto answer = co_await attempt(provider);
        if (answer.outcome) {
            if (telemetry) telemetry->llm_provider_request(provider.name, core::ProviderStatus::ok);
            co_return std::move(*answer.outcome);
        }
        const auto next = std::next(current);
        if (answer.may_fallthrough && next != providers.end()) {
            if (telemetry) telemetry->llm_provider_request(provider.name, core::ProviderStatus::fallthrough);
            tel::Warn("llm: provider fallthrough trace_id={} kind={} from='{}' to='{}' code={}", trace_id, kind,
                      provider.name, next->name, answer.outcome.error().code_name());
            continue;
        }
        if (telemetry) telemetry->llm_provider_request(provider.name, core::ProviderStatus::error);
        co_return std::unexpected(std::move(answer.outcome.error()));
    }
    co_return std::unexpected(
        core::Error{core::ErrorCode::llm_unavailable, "no model provider answered", std::move(trace_id)});
}

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_PROVIDER_FALLTHROUGH_HPP
