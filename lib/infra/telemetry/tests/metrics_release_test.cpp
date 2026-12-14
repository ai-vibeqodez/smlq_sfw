/** @file metrics_release_test.cpp The release's four metrics: the bus failure counter, the active-chat gauge, the
    storage sampler's bytes and the last verified backup's instant. None carries a chat, user or path label */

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

TEST_CASE("telemetry: the release gauges exist unlabelled at zero", "[telemetry][metrics][release]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;
    const auto text = telemetry.render();
    REQUIRE(has(text, "bus_handler_failures_total 0\n"));
    REQUIRE(has(text, "active_chats 0\n"));
    REQUIRE(has(text, "storage_size_bytes 0\n"));
    REQUIRE(has(text, "backup_last_success_timestamp_seconds 0\n"));
    /* No id, path or filename became a label: the releases' families are all bare series. */
    REQUIRE_FALSE(has(text, "active_chats{"));
    REQUIRE_FALSE(has(text, "storage_size_bytes{"));
    REQUIRE_FALSE(has(text, "backup_last_success_timestamp_seconds{"));
    REQUIRE_FALSE(has(text, "bus_handler_failures_total{"));
}

TEST_CASE("telemetry: a handler failure, the sampler's values and the active-chat set move their gauges",
          "[telemetry][metrics][release]") {
    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    telemetry.bus_handler_failure();
    telemetry.set_storage_bytes(4096);
    telemetry.set_backup_last_success(core::Timestamp{std::chrono::milliseconds{1765000000000}});
    /* Two chats, one of them repeating, and a zero id the channel never sends: the gauge counts distinct chats. */
    telemetry.chat_active(1000);
    telemetry.chat_active(2000);
    telemetry.chat_active(1000);
    telemetry.chat_active(0);

    const auto text = telemetry.render();
    REQUIRE(has(text, "bus_handler_failures_total 1\n"));
    REQUIRE(has(text, "storage_size_bytes 4096\n"));
    REQUIRE(has(text, "backup_last_success_timestamp_seconds 1765000000\n"));
    REQUIRE(has(text, "active_chats 2\n"));
    REQUIRE_FALSE(has(text, "active_chats{"));
    /* A render only recomputes the gauge; it does not mutate another metric's value. */
    REQUIRE(has(text, "bus_handler_failures_total 1\n"));
}
