/** @file provider_fallthrough.hpp The one ordered-provider loop both chat and embeddings share: try index 0, move on
    while the failing attempt is retryable, skip an entry whose daily cap is reached, and report one provider outcome
    per attempt sequence */

#ifndef INFRA_LLM_PROVIDER_FALLTHROUGH_HPP
#define INFRA_LLM_PROVIDER_FALLTHROUGH_HPP

/* The loop is deliberately free of a chat/embedding branch: an attempt owns its request, deadlines and validation and
   answers the one error it reached plus whether a later provider is worth trying. The loop owns priority order, the
   fallthrough decision, the daily-cap check and the provider labels; it never sees a request body, an api key or a
   response. */

#include "llm/llama_client.hpp"

#include "core/telemetry/labels.hpp"
#include "telemetry/logger.hpp"

#include <fmt/format.h>

#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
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

/* The UTC day text the caps are keyed by. The clock is the client's injected one, so a test moves the date without
   touching the host clock and a restart on the same day reads the same row. */
[[nodiscard]] inline std::string utc_day(std::chrono::system_clock::time_point now) {
    const auto day = std::chrono::floor<std::chrono::days>(now);
    const std::chrono::year_month_day date{day};
    return fmt::format("{:04}-{:02}-{:02}", static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                       static_cast<unsigned>(date.day()));
}

/* Integer micro-units per million tokens, with the multiplication reduced before it can overflow and saturation at
   int64's ceiling. Money never passes through a floating point. */
[[nodiscard]] inline std::int64_t mul_div_micros(std::int64_t tokens, std::int64_t rate) {
    if (tokens <= 0 || rate <= 0) return 0;
    constexpr std::int64_t kDiv = 1'000'000;
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    const std::int64_t rate_q = rate / kDiv;
    const std::int64_t rate_r = rate % kDiv;
    const auto saturate = [](std::int64_t left, std::int64_t right) {
        return left > std::numeric_limits<std::int64_t>::max() - right ? std::numeric_limits<std::int64_t>::max()
                                                                       : left + right;
    };
    if (rate_q != 0 && tokens > kMax / rate_q) return kMax;
    const std::int64_t whole = tokens * rate_q;
    const std::int64_t tokens_q = tokens / kDiv;
    if (rate_r != 0 && tokens_q > kMax / rate_r) return kMax;
    const std::int64_t middle = tokens_q * rate_r;
    const std::int64_t tail = ((tokens % kDiv) * rate_r) / kDiv;
    return saturate(saturate(whole, middle), tail);
}

[[nodiscard]] inline std::int64_t estimated_cost_micros(const core::ProviderUsage& usage,
                                                        const ProviderOptions& provider) {
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    const auto add = [](std::int64_t left, std::int64_t right) { return left > kMax - right ? kMax : left + right; };
    const auto input = provider.input_cost_micros_per_mtok.value_or(0);
    const auto output = provider.output_cost_micros_per_mtok.value_or(0);
    const auto prompt = mul_div_micros(usage.prompt_tokens, input);
    const auto completion = mul_div_micros(usage.completion_tokens, output);
    const auto embedding = mul_div_micros(usage.embedding_tokens, input);
    return add(add(prompt, completion), embedding);
}

/* At or over either configured cap ends that provider's day for every later call, until the UTC date rolls over. */
[[nodiscard]] inline bool over_daily_cap(const core::ProviderUsage& usage, const ProviderOptions& provider) {
    if (provider.daily_token_cap) {
        const auto tokens = usage.prompt_tokens + usage.completion_tokens + usage.embedding_tokens;
        if (tokens >= *provider.daily_token_cap) return true;
    }
    if (provider.daily_cost_micros && usage.cost_micros >= *provider.daily_cost_micros) return true;
    return false;
}

/* What a provider call needs to find and record its daily counters: the store and the date its clock named. */
struct ProviderUsageContext {
    std::shared_ptr<core::IMemoryStore> memory;
    std::string day;
};

/* Tries each provider in order. Each attempt answers an `outcome`, whether `may_fallthrough` is true and the usage
   the server reported; the loop owns the pre-attempt daily-cap check and the post-success write. A success records
   `ok`; a failure that stops records `error`; an entry whose day's total reaches either cap is `quota` and moves on
   without an attempt. A write the successful call cannot make is one `Warn`; the reply is already the caller's. The
   provider label is the configured name, never the endpoint, key or a model's answer. */
template <typename Result, typename Attempt>
aw::tpl::threading::tasks::Task<std::expected<Result, core::Error>>
run_provider_fallthrough(std::span<const ProviderOptions> providers, std::shared_ptr<core::ITelemetry> telemetry,
                         core::TraceId trace_id, std::string_view kind, ProviderUsageContext usage, Attempt attempt) {
    if (providers.empty()) {
        tel::Error("llm: no {} provider is configured trace_id={}", kind, trace_id);
        co_return std::unexpected(
            core::Error{core::ErrorCode::llm_unavailable, "no model provider is configured", trace_id});
    }
    for (auto current = providers.begin(); current != providers.end(); ++current) {
        const auto& provider = *current;
        if (usage.memory && (provider.daily_token_cap || provider.daily_cost_micros)) {
            auto stored = co_await usage.memory->provider_usage(trace_id, provider.name, usage.day);
            if (!stored) {
                tel::Warn("llm: provider usage not read trace_id={} kind={} provider='{}' code={}: {}", trace_id, kind,
                          provider.name, stored.error().code_name(), stored.error().message);
            } else {
                /* No row is the same zero total as a row of zeros: a zero cap is reached before the first attempt. */
                const auto today = stored->has_value() ? **stored : core::ProviderUsage{};
                if (over_daily_cap(today, provider)) {
                    if (telemetry) {
                        telemetry->llm_provider_request(provider.name, core::ProviderStatus::quota);
                        telemetry->llm_provider_skipped(provider.name, core::ProviderSkipReason::daily_cap);
                    }
                    tel::Warn("llm: provider daily cap reached trace_id={} kind={} provider='{}' day={}", trace_id,
                              kind, provider.name, usage.day);
                    continue;
                }
            }
        }
        auto answer = co_await attempt(provider);
        if (answer.outcome) {
            if (telemetry) {
                telemetry->llm_provider_request(provider.name, core::ProviderStatus::ok);
                telemetry->llm_provider_tokens(provider.name, answer.usage.prompt_tokens +
                                                                  answer.usage.completion_tokens +
                                                                  answer.usage.embedding_tokens);
            }
            if (!answer.usage_reported)
                tel::Warn("llm: provider response has no usage trace_id={} kind={} provider='{}'", trace_id, kind,
                          provider.name);
            if (usage.memory) {
                auto recorded = answer.usage;
                recorded.cost_micros = estimated_cost_micros(recorded, provider);
                auto write = co_await usage.memory->add_provider_usage(trace_id, provider.name, usage.day, recorded);
                if (!write) {
                    tel::Warn("llm: provider usage not stored trace_id={} kind={} provider='{}' code={}: {}", trace_id,
                              kind, provider.name, write.error().code_name(), write.error().message);
                }
            }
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
