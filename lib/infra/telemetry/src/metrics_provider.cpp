/** @file metrics_provider.cpp The ordered providers' three families: each attempt's outcome, the successful call's
    reported token total, and the entries a daily cap skipped before any attempt */

#include "metrics_impl.hpp"

#include "metrics_labels.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::telemetry {

void Telemetry::build_provider_families(Impl& impl) {
    impl.llm_providers = &prometheus::BuildCounter()
                              .Name("llm_provider_requests_total")
                              .Help("One ordered provider's outcome per chat or embedding call; quota is a skip")
                              .Register(*impl.registry);
    impl.llm_provider_tokens = &prometheus::BuildCounter()
                                    .Name("llm_provider_tokens_total")
                                    .Help("Tokens a successful provider call reported: prompt and completion for chat, "
                                          "prompt for an embedding")
                                    .Register(*impl.registry);
    impl.llm_provider_skipped = &prometheus::BuildCounter()
                                     .Name("llm_provider_skipped_total")
                                     .Help("Providers skipped before an attempt, by the cap that refused them")
                                     .Register(*impl.registry);
}

void Telemetry::llm_provider_request(std::string_view provider, core::ProviderStatus status) {
    impl_->llm_providers->Add({{"provider", std::string{provider}}, {"status", label(status)}}).Increment();
}

void Telemetry::llm_provider_tokens(std::string_view provider, std::int64_t tokens) {
    impl_->llm_provider_tokens->Add({{"provider", std::string{provider}}}).Increment(static_cast<double>(tokens));
}

void Telemetry::llm_provider_skipped(std::string_view provider, core::ProviderSkipReason reason) {
    impl_->llm_provider_skipped->Add({{"provider", std::string{provider}}, {"reason", label(reason)}}).Increment();
}

} // namespace aw::smlq_sfw::telemetry
