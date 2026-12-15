/** @file labels_provider.hpp The bounded provider label vocabularies — attempt outcome and skip reason — split from
    labels.hpp for its 500-line ceiling */

#ifndef CORE_TELEMETRY_LABELS_PROVIDER_HPP
#define CORE_TELEMETRY_LABELS_PROVIDER_HPP

#include <cstdint>
#include <string_view>

namespace aw::smlq_sfw::core {

/* What one resolved provider did in the ordered list: ok answered; fallthrough failed and the next provider was
   tried; quota was skipped before any attempt because its daily cap was reached; error stopped the call (a terminal
   status, or the last provider's retryable failure). The configured provider name is the label, bounded by the
   config's [a-z0-9-] rule and never a key or an endpoint. */
enum class ProviderStatus : std::uint8_t { ok, fallthrough, quota, error };
/* Why a provider was skipped before an attempt. `daily_cap` is today's token or cost total already reaching the
   configured cap; the skip is counted apart from an attempted provider's outcome. */
enum class ProviderSkipReason : std::uint8_t { daily_cap };

/* The spelling of a provider attempt's outcome in the metric set. */
[[nodiscard]] constexpr std::string_view provider_status_name(ProviderStatus status) noexcept {
    switch (status) {
    case ProviderStatus::ok:
        return "ok";
    case ProviderStatus::fallthrough:
        return "fallthrough";
    case ProviderStatus::quota:
        return "quota";
    case ProviderStatus::error:
        return "error";
    }
    return "error";
}

/* The spelling of a provider skip's reason in the metric set. */
[[nodiscard]] constexpr std::string_view provider_skip_reason_name(ProviderSkipReason reason) noexcept {
    switch (reason) {
    case ProviderSkipReason::daily_cap:
        return "daily_cap";
    }
    return "daily_cap";
}

} // namespace aw::smlq_sfw::core

#endif // CORE_TELEMETRY_LABELS_PROVIDER_HPP
