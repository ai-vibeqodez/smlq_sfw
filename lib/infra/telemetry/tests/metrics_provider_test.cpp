/** @file metrics_provider_test.cpp The ordered model providers' one labelled family: each provider's name from the
    config is the label, with the three bounded outcomes, and no other metric family is touched */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("telemetry: llm_provider_requests_total carries the provider name and bounded outcomes",
          "[telemetry][metrics]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    telemetry.llm_provider_request("primary", core::ProviderStatus::ok);
    telemetry.llm_provider_request("fallback", core::ProviderStatus::fallthrough);
    telemetry.llm_provider_request("fallback", core::ProviderStatus::error);

    const auto text = telemetry.render();
    REQUIRE(has(text, R"(llm_provider_requests_total{provider="primary",status="ok"} 1)"));
    REQUIRE(has(text, R"(llm_provider_requests_total{provider="fallback",status="fallthrough"} 1)"));
    REQUIRE(has(text, R"(llm_provider_requests_total{provider="fallback",status="error"} 1)"));
    REQUIRE_FALSE(has(text, R"(llm_provider_requests_total{provider="primary",status="fallthrough"})"));
}
