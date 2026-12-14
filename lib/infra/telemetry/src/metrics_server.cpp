/** @file metrics_server.cpp MetricsServer — civetweb behind the three pages: the two collected ones and the readiness
    answer, whose status a collectable cannot carry */

#include "metrics_server.hpp"

#include <CivetServer.h>
#include <civetweb.h>

#include <prometheus/text_serializer.h>

#include <fmt/core.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::telemetry {

namespace {

/* The exposition format the Prometheus scraper reads; the two health pages are prose, so they carry no version. */
constexpr std::string_view kMetricsType = "text/plain; version=0.0.4; charset=utf-8";
constexpr std::string_view kTextType = "text/plain; charset=utf-8";

const char* reason(int status) noexcept {
    return status == 200 ? "OK" : "Service Unavailable";
}

/* One answer, headers and body: the length is a header, so the client reads exactly the body and the connection is
   closed behind it rather than kept for a second request. The request line, its method and its query are never
   echoed — a client's text stays the client's. */
void write_answer(mg_connection* conn, int status, std::string_view type, const std::string& body) {
    const std::string header = fmt::format("HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\n"
                                           "Connection: close\r\n\r\n",
                                           status, reason(status), type, body.size());
    mg_write(conn, header.data(), header.size());
    mg_write(conn, body.data(), body.size());
}

/* A page that is only collected metrics: /metrics' registry and health gauges, or /health's gauges alone. Always 200
   — liveness is never the external services'. */
class CollectableHandler final : public CivetHandler {
public:
    /* `extra` is the second collected set, or null for the page a single collectable answers. */
    CollectableHandler(const prometheus::Collectable& primary, const prometheus::Collectable* extra)
        : primary_(primary),
          extra_(extra) {}

    bool handleGet(CivetServer* /*server*/, mg_connection* conn) override {
        auto families = primary_.Collect();
        if (extra_ != nullptr) {
            for (auto& family : extra_->Collect())
                families.push_back(std::move(family));
        }
        write_answer(conn, 200, kMetricsType, prometheus::TextSerializer().Serialize(families));
        return true;
    }

private:
    const prometheus::Collectable& primary_;
    const prometheus::Collectable* extra_;
};

/* Readiness: a status, which is what the collectables above cannot carry. */
class ReadyHandler final : public CivetHandler {
public:
    explicit ReadyHandler(const HealthState& state)
        : state_(state) {}

    bool handleGet(CivetServer* /*server*/, mg_connection* conn) override {
        const auto answer = readiness_answer(state_);
        write_answer(conn, answer.status, kTextType, answer.body);
        return true;
    }

private:
    const HealthState& state_;
};

} // namespace

struct MetricsServer::Pages {
    /* The handlers before the server, because members are destroyed in reverse declaration order: the server's
       threads stop before a handler they could still be inside is gone. */
    std::vector<std::unique_ptr<CivetHandler>> handlers;
    std::unique_ptr<CivetServer> server;
};

MetricsServer::MetricsServer(const prometheus::Collectable& registry, const prometheus::Collectable& health,
                             const HealthState& state, std::string_view bind)
    : pages_(std::make_unique<Pages>()) {
    pages_->handlers.push_back(std::make_unique<CollectableHandler>(registry, &health));
    pages_->handlers.push_back(std::make_unique<CollectableHandler>(health, nullptr));
    pages_->handlers.push_back(std::make_unique<ReadyHandler>(state));
    /* The defaults are two worker threads and no request deadline; a few slow or half-open scrapes would occupy both
       and leave the container health check unanswered. Four threads and a 5 s deadline bound that. They are civetweb
       options, so the server is built from the option list. A bind it cannot take throws, which is the caller's
       configuration error. */
    std::vector<std::string> options{
        "listening_ports", std::string{bind}, "num_threads", "4", "request_timeout_ms", "5000"};
    pages_->server = std::make_unique<CivetServer>(options);
    pages_->server->addHandler("/metrics", *pages_->handlers.at(0));
    pages_->server->addHandler("/health", *pages_->handlers.at(1));
    pages_->server->addHandler("/ready", *pages_->handlers.at(2));
}

MetricsServer::~MetricsServer() = default;

} // namespace aw::smlq_sfw::telemetry
