/** @file metrics_server.hpp MetricsServer — the one HTTP server behind /metrics, /health and /ready */

/* Private src/ header: the server's own types (civetweb) stay in the implementation, and what a caller names is the
   three paths it serves and the state they read. */

#ifndef TELEMETRY_SRC_METRICS_SERVER_HPP
#define TELEMETRY_SRC_METRICS_SERVER_HPP

#include "telemetry/metrics.hpp"

#include <prometheus/collectable.h>

#include <memory>
#include <string_view>

namespace aw::smlq_sfw::telemetry {

/**
 * Serves the three pages on `bind` ("host:port") from the instant it is built until its destruction, which stops the
 * server's threads before it goes: /metrics is `registry` plus the health gauges, /health is the health gauges alone
 * (always 200 — the liveness page), and /ready is readiness_answer() over `state`, 200 or 503. It reads both
 * collectables and the state on the server's worker threads, so every one of them is lock-free or mutex-guarded.
 * A bind it cannot take throws (the caller turns that into a configuration error).
 */
class MetricsServer {
public:
    MetricsServer(const prometheus::Collectable& registry, const prometheus::Collectable& health,
                  const HealthState& state, std::string_view bind);
    ~MetricsServer();

    MetricsServer(const MetricsServer&) = delete;
    MetricsServer(MetricsServer&&) = delete;
    MetricsServer& operator=(const MetricsServer&) = delete;
    MetricsServer& operator=(MetricsServer&&) = delete;

private:
    /* Defined beside the server: it holds the civetweb server and the three handlers, so this header names neither. */
    struct Pages;
    std::unique_ptr<Pages> pages_;
};

} // namespace aw::smlq_sfw::telemetry

#endif // TELEMETRY_SRC_METRICS_SERVER_HPP
