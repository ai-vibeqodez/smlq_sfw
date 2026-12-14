/** @file metrics_http_test.cpp The one telemetry test that talks to the HTTP server over a real socket.
    POSIX-only: CMake compiles it only where the POSIX half of lib/platform is built, so a Windows build carries no
    Winsock copy of this client that no test run has ever exercised. The three portable cases in metrics_test.cpp
    run on both hosts. */
#include "telemetry/metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <array>
#include <cstdint>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace core = aw::smlq_sfw::core;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

bool has(const std::string& text, const std::string& needle) {
    return text.contains(needle);
}

/* bind and connect take a sockaddr*: the POSIX API has no typed way to pass a sockaddr_in. */
sockaddr* as_sockaddr(sockaddr_in& addr) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) — the cast the POSIX socket API requires
    return reinterpret_cast<sockaddr*>(&addr);
}

/* Asks the kernel for a free loopback port. */
int free_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    REQUIRE(::bind(fd, as_sockaddr(addr), len) == 0);
    REQUIRE(::getsockname(fd, as_sockaddr(addr), &len) == 0);
    ::close(fd);
    return ntohs(addr.sin_port);
}

/* Minimal HTTP/1.0 GET: returns the whole response, headers included. */
std::string http_get(int port, const std::string& path) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(fd, as_sockaddr(addr), sizeof(addr)) == 0);
    const std::string req = "GET " + path + " HTTP/1.0\r\nHost: x\r\n\r\n";
    REQUIRE(::send(fd, req.data(), req.size(), 0) == static_cast<ssize_t>(req.size()));
    std::string out;
    std::array<char, 4096> buf{};
    for (ssize_t n = 0; (n = ::recv(fd, buf.data(), buf.size(), 0)) > 0;) {
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
}

} // namespace

TEST_CASE("telemetry: /health and /metrics are served over HTTP", "[telemetry][http]") {
    const int port = free_port();
    auto created = tel::Telemetry::create("127.0.0.1:" + std::to_string(port));
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    /* What the container health check greps for. */
    REQUIRE(has(http_get(port, "/health"), "tg_health_authorized 0\n"));
    telemetry.set_authorized(true);
    REQUIRE(has(http_get(port, "/health"), "tg_health_authorized 1\n"));

    telemetry.message_received(core::ReceiveStatus::accepted);
    telemetry.llm_request(core::LlmStatus::ok);
    const auto metrics = http_get(port, "/metrics");
    REQUIRE(has(metrics, R"(tg_messages_received_total{status="accepted"} 1)"));
    REQUIRE(has(metrics, R"(llm_requests_total{status="ok"} 1)"));
    REQUIRE(has(metrics, "tg_health_authorized 1\n"));
    /* /health carries gauges only — the LLM gauge among them, for an operator who asks since when the model
       last answered. */
    const auto health = http_get(port, "/health");
    REQUIRE_FALSE(has(health, "tg_messages_received_total"));
    REQUIRE_FALSE(has(health, "llm_requests_total"));
    REQUIRE_FALSE(has(health, "llm_health_last_ok_timestamp_seconds 0\n"));
}

TEST_CASE("telemetry: /ready is 503 until the session, the schema and the model answered, and /health is not",
          "[telemetry][http]") {
    const int port = free_port();
    auto created = tel::Telemetry::create("127.0.0.1:" + std::to_string(port));
    REQUIRE(created.has_value());
    auto& telemetry = **created;

    /* Nothing has reported yet: every unmet condition is named, and liveness is untouched by any of them. */
    const auto nothing = http_get(port, "/ready");
    REQUIRE(nothing.starts_with("HTTP/1.1 503 "));
    REQUIRE(has(nothing, "not ready\n"));
    REQUIRE(has(nothing, "telegram: the session is not authorized\n"));
    REQUIRE(has(nothing, "telegram: the transport is not connected\n"));
    REQUIRE(has(nothing, "storage: the schema is not migrated to this build\n"));
    REQUIRE(has(nothing, "model: no completion has succeeded since the start\n"));
    REQUIRE(http_get(port, "/health").starts_with("HTTP/1.1 200 "));

    /* One condition at a time: the body names what is still missing, and only that. */
    telemetry.set_authorized(true);
    const auto unauthorized = http_get(port, "/ready");
    REQUIRE(unauthorized.starts_with("HTTP/1.1 503 "));
    REQUIRE_FALSE(has(unauthorized, "the session is not authorized"));
    REQUIRE(has(unauthorized, "the transport is not connected\n"));

    telemetry.set_connection_state(core::ConnectionState::ready);
    REQUIRE(has(http_get(port, "/ready"), "the schema is not migrated"));

    telemetry.set_migrations_complete();
    const auto model = http_get(port, "/ready");
    REQUIRE(model.starts_with("HTTP/1.1 503 "));
    REQUIRE_FALSE(has(model, "the schema is not migrated"));
    REQUIRE(has(model, "model: no completion has succeeded since the start\n"));

    /* The one success readiness waits on; a later failure never takes it back, because the model answered. */
    telemetry.llm_request(core::LlmStatus::ok);
    REQUIRE(http_get(port, "/ready").starts_with("HTTP/1.1 200 "));
    REQUIRE(has(http_get(port, "/ready"), "ready\n"));
    telemetry.llm_request(core::LlmStatus::timeout);
    REQUIRE(http_get(port, "/ready").starts_with("HTTP/1.1 200 "));

    /* A lost transport is readiness's condition and never liveness's: the process answers both pages throughout. */
    telemetry.set_connection_state(core::ConnectionState::connecting);
    const auto lost = http_get(port, "/ready");
    REQUIRE(lost.starts_with("HTTP/1.1 503 "));
    REQUIRE(has(lost, "telegram: the transport is not connected\n"));
    REQUIRE(http_get(port, "/health").starts_with("HTTP/1.1 200 "));
    REQUIRE(has(http_get(port, "/health"), "tg_health_connected 0\n"));
}
