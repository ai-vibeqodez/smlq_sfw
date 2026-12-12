/** @file address.cpp Endpoint::parse, MetricsBind::parse, TcpEndpoint::parse and the serializers: the checked
    addresses the config holds, whose rules live here so a rejected text cannot become one. */

#include "core/config/address.hpp"

#include "config/address_json.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <system_error>
#include <string>
#include <string_view>
#include <utility>

namespace {

constexpr std::string_view kEndpointRule =
    "must be an HTTP(S) base URL without userinfo, query, fragment, whitespace, control bytes, or trailing slash";
constexpr std::string_view kBindRule = "must be host:port (an IPv6 host in brackets) with port 1-65535";
constexpr std::string_view kTcpRule = "must be tcp://host:port with a DNS name or IPv4 host and port 1-65535";

/* A URL or a bind address may hold any byte but whitespace and control characters: a space, a tab or a newline in the
   request line is the injection these rule out. Whether the rest is a legal URL is libcurl's call, not this file's. */
bool has_no_space_or_control(std::string_view text) {
    return std::ranges::none_of(text, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::iscntrl(byte) != 0 || byte == ' ';
    });
}

/* The port half of an address: decimal digits only, the whole text, in 1-65535. */
bool whole_port(std::string_view text, int& port) {
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), port);
    return ec == std::errc{} && end == text.data() + text.size() && port >= 1 && port <= 65535;
}

} // namespace

namespace aw::smlq_sfw::core {

std::expected<Endpoint, std::string> Endpoint::parse(std::string_view text) {
    auto rest = std::string_view{};
    if (text.starts_with("https://")) {
        rest = text.substr(std::string_view{"https://"}.size());
    } else if (text.starts_with("http://")) {
        rest = text.substr(std::string_view{"http://"}.size());
    } else {
        return std::unexpected(std::string{kEndpointRule});
    }
    /* The authority is everything before the first path segment, and userinfo can only be there: a password in it
       would be printed by the Debug line that records the resolved configuration. */
    const auto authority = rest.substr(0, rest.find('/'));
    if (authority.empty() || authority.front() == ':' || authority.contains('@') ||
        (!rest.empty() && rest.ends_with('/')) || text.find_first_of("?#") != std::string_view::npos ||
        !has_no_space_or_control(text)) {
        return std::unexpected(std::string{kEndpointRule});
    }
    return Endpoint{std::string{text}};
}

std::expected<MetricsBind, std::string> MetricsBind::parse(std::string_view text) {
    const auto separator = text.rfind(':');
    if (separator == std::string_view::npos || separator == 0) return std::unexpected(std::string{kBindRule});
    auto host = text.substr(0, separator);
    /* A bare IPv6 address is ambiguous — its own colons would read as the port separator — so the literal must be
       bracketed, which also rules out a bracketed address with no port at all. */
    if (host.starts_with('[')) {
        if (!host.ends_with(']') || host.size() < 3) return std::unexpected(std::string{kBindRule});
        host = host.substr(1, host.size() - 2);
    } else if (host.contains(':')) {
        return std::unexpected(std::string{kBindRule});
    }
    int port = 0;
    if (host.empty() || !has_no_space_or_control(host) || !whole_port(text.substr(separator + 1), port)) {
        return std::unexpected(std::string{kBindRule});
    }
    return MetricsBind{std::string{text}};
}

std::expected<TcpEndpoint, std::string> TcpEndpoint::parse(std::string_view text) {
    /* One colon, the one before the port: a host with a colon in it is an IPv6 literal, which this address does
       not name — a service reached by a bracketed literal would need the bracket rule too, and none exists. */
    if (!text.starts_with("tcp://")) return std::unexpected(std::string{kTcpRule});
    const auto authority = text.substr(std::string_view{"tcp://"}.size());
    const auto separator = authority.find(':');
    if (separator == std::string_view::npos || authority.rfind(':') != separator) {
        return std::unexpected(std::string{kTcpRule});
    }
    const auto host = authority.substr(0, separator);
    /* A DNS name or an IPv4 literal: letters, digits, dots and hyphens. Anything else — a slash, an at-sign, a
       space — is a path, a userinfo or a typo that has no place in a TCP address. */
    const bool named = !host.empty() && std::ranges::all_of(host, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::isalnum(byte) != 0 || c == '.' || c == '-';
    });
    int port = 0;
    if (!named || !whole_port(authority.substr(separator + 1), port)) {
        return std::unexpected(std::string{kTcpRule});
    }
    return TcpEndpoint{std::string{text}, std::string{host}, static_cast<std::uint16_t>(port)};
}

} // namespace aw::smlq_sfw::core

namespace nlohmann {

aw::smlq_sfw::core::Endpoint adl_serializer<aw::smlq_sfw::core::Endpoint>::from_json(const json& j) {
    auto parsed = aw::smlq_sfw::core::Endpoint::parse(j.get<std::string>());
    if (!parsed) throw json::type_error::create(302, parsed.error(), &j);
    return std::move(*parsed);
}

void adl_serializer<aw::smlq_sfw::core::Endpoint>::to_json(json& j, const aw::smlq_sfw::core::Endpoint& value) {
    j = value.str();
}

aw::smlq_sfw::core::TcpEndpoint adl_serializer<aw::smlq_sfw::core::TcpEndpoint>::from_json(const json& j) {
    auto parsed = aw::smlq_sfw::core::TcpEndpoint::parse(j.get<std::string>());
    if (!parsed) throw json::type_error::create(302, parsed.error(), &j);
    return std::move(*parsed);
}

void adl_serializer<aw::smlq_sfw::core::TcpEndpoint>::to_json(json& j, const aw::smlq_sfw::core::TcpEndpoint& value) {
    j = value.str();
}

} // namespace nlohmann
