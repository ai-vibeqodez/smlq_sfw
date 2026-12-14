/** @file address.hpp Endpoint, MetricsBind and TcpEndpoint — the address types a config holds, each validated by
    construction */

#ifndef CORE_CONFIG_ADDRESS_HPP
#define CORE_CONFIG_ADDRESS_HPP

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core {

/* An HTTP(S) base URL a client appends its paths to — validated once, by construction: the scheme is http or https,
   a host is present, and the text carries no userinfo, query, fragment, whitespace, control byte or trailing slash.
   Each of those would land inside the request line, and userinfo would put a password in a URL this process logs.
   The check cannot be forgotten at a second call site because no other way to make one exists. */
class Endpoint {
public:
    /* Holds the endpoint when the text is a base URL, and the rule it breaks otherwise. The reason is the rule alone,
       without a key, so each setting names itself; it never echoes the text, which may carry a credential. */
    [[nodiscard]] static std::expected<Endpoint, std::string> parse(std::string_view text);

    /* The text as written: what the client appends to, what a log line prints. */
    [[nodiscard]] const std::string& str() const noexcept { return text_; }
    [[nodiscard]] std::string_view view() const noexcept { return text_; }

    [[nodiscard]] friend bool operator==(const Endpoint& lhs, const Endpoint& rhs) = default;
    [[nodiscard]] friend bool operator==(const Endpoint& lhs, std::string_view rhs) noexcept {
        return lhs.text_ == rhs;
    }

private:
    explicit Endpoint(std::string text)
        : text_(std::move(text)) {}

    std::string text_;
};

/* The address /metrics and /health are served on: host:port, an IPv6 host in brackets. The port is checked here, so
   a typo fails the configuration instead of the HTTP server halfway through start-up. */
class MetricsBind {
public:
    /* Holds the bind address when the text is host:port with a port in 1-65535, and the rule it breaks otherwise,
       without a key. */
    [[nodiscard]] static std::expected<MetricsBind, std::string> parse(std::string_view text);

    [[nodiscard]] const std::string& str() const noexcept { return text_; }
    [[nodiscard]] std::string_view view() const noexcept { return text_; }

    [[nodiscard]] friend bool operator==(const MetricsBind& lhs, const MetricsBind& rhs) = default;
    [[nodiscard]] friend bool operator==(const MetricsBind& lhs, std::string_view rhs) noexcept {
        return lhs.text_ == rhs;
    }

private:
    explicit MetricsBind(std::string text)
        : text_(std::move(text)) {}

    std::string text_;
};

/* Where a client that does not speak HTTP connects: tcp://host:port, a DNS name or an IPv4 literal and a port in
   1-65535 — the Wyoming speech service. Validated once, by construction: the host is a name getaddrinfo takes and
   nothing else, because a userinfo, a path, a query or a fragment has nowhere to go in a TCP connection, and the
   text is what the start-up record logs. */
class TcpEndpoint {
public:
    /* Holds the endpoint when the text is that shape, and the rule it breaks otherwise, without a key. */
    [[nodiscard]] static std::expected<TcpEndpoint, std::string> parse(std::string_view text);

    /* The text as written: what a log line prints. */
    [[nodiscard]] const std::string& str() const noexcept { return text_; }
    /* The two parts the socket needs. */
    [[nodiscard]] std::string_view host() const noexcept { return host_; }
    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    [[nodiscard]] friend bool operator==(const TcpEndpoint& lhs, const TcpEndpoint& rhs) = default;
    [[nodiscard]] friend bool operator==(const TcpEndpoint& lhs, std::string_view rhs) noexcept {
        return lhs.text_ == rhs;
    }

private:
    TcpEndpoint(std::string text, std::string host, std::uint16_t port)
        : text_(std::move(text)),
          host_(std::move(host)),
          port_(port) {}

    std::string text_;
    std::string host_;
    std::uint16_t port_;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_ADDRESS_HPP
