/** @file metrics_recall_test.cpp Recall's gate counter and top-score histogram: two fixed labels, a bounded score,
    and no text or id in either series */

#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

} // namespace

TEST_CASE("telemetry: the recall gate and the top-score histogram follow their calls", "[telemetry][metrics][recall]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    const auto zero = telemetry.render();
    REQUIRE(has(zero, R"(recall_gate_total{status="searched"} 0)"));
    REQUIRE(has(zero, R"(recall_gate_total{status="skipped"} 0)"));
    REQUIRE(has(zero, R"(query_rewrite_total{status="ok"} 0)"));
    REQUIRE(has(zero, R"(query_rewrite_total{status="fallback"} 0)"));
    REQUIRE(has(zero, R"(query_rewrite_total{status="skipped"} 0)"));
    REQUIRE(has(zero, "memory_search_top_score_count 0"));
    REQUIRE(has(zero, R"(rerank_requests_total{status="ok"} 0)"));
    REQUIRE(has(zero, R"(rerank_requests_total{status="disabled"} 0)"));
    REQUIRE(has(zero, R"(rerank_requests_total{status="error"} 0)"));
    REQUIRE(has(zero, "rerank_latency_seconds_count 0"));

    telemetry.recall_gate(core::RecallGateStatus::searched);
    telemetry.recall_gate(core::RecallGateStatus::skipped);
    telemetry.query_rewrite(core::QueryRewriteStatus::ok);
    telemetry.query_rewrite(core::QueryRewriteStatus::fallback);
    telemetry.query_rewrite(core::QueryRewriteStatus::skipped);
    telemetry.observe_memory_search_top_score(0.75);
    telemetry.rerank_request(core::RerankStatus::ok);
    telemetry.rerank_request(core::RerankStatus::disabled);
    telemetry.rerank_request(core::RerankStatus::error);
    telemetry.observe_rerank_latency(std::chrono::milliseconds{5});

    const auto text = telemetry.render();
    REQUIRE(has(text, R"(recall_gate_total{status="searched"} 1)"));
    REQUIRE(has(text, R"(recall_gate_total{status="skipped"} 1)"));
    REQUIRE(has(text, R"(query_rewrite_total{status="ok"} 1)"));
    REQUIRE(has(text, R"(query_rewrite_total{status="fallback"} 1)"));
    REQUIRE(has(text, R"(query_rewrite_total{status="skipped"} 1)"));
    REQUIRE(has(text, "memory_search_top_score_count 1"));
    REQUIRE(has(text, R"(memory_search_top_score_bucket{le="0.8"} 1)"));
    REQUIRE(has(text, R"(rerank_requests_total{status="ok"} 1)"));
    REQUIRE(has(text, R"(rerank_requests_total{status="disabled"} 1)"));
    REQUIRE(has(text, R"(rerank_requests_total{status="error"} 1)"));
    REQUIRE(has(text, "rerank_latency_seconds_count 1"));
    REQUIRE(has(text, R"(rerank_latency_seconds_bucket{le="0.005"} 1)"));
}
