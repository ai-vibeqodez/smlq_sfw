/** @file web_url.cpp WebUrl::parse — the address rule of the Web phase: the scheme, the authority and its port, the
    path and the query kept as written, the fragment dropped, and no loopback host or IPv4 literal outside the
    globally routable space */

#include "core/web/web_url.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <ranges>
#include <string>
#include <system_error>

namespace aw::smlq_sfw::core::web {

namespace {

constexpr std::string_view kWebUrlRule =
    "must be an https:// URL with a DNS name or IPv4 host, an optional port 1-65535, and no userinfo, whitespace or "
    "control bytes";

/* A URL may hold any byte but whitespace and control characters: a space, a tab or a newline in the request line is
   the injection this rules out (core::Endpoint's rule, for a page's address). */
bool has_no_space_or_control(std::string_view text) {
    return std::ranges::none_of(text, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return std::iscntrl(byte) != 0 || byte == ' ';
    });
}

bool iequals(std::string_view text, std::string_view lower) {
    return text.size() == lower.size() && std::ranges::equal(text, lower, [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == b;
           });
}

/* A DNS name or an IPv4 literal: letters, digits, dots and hyphens, a letter or a digit first and last. Anything
   else — a slash, an at-sign, a bracket, an underscore — is a path, a userinfo or an IPv6 literal this rule does not
   name. */
bool is_named_host(std::string_view host) {
    const auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    return !host.empty() && alnum(host.front()) && alnum(host.back()) &&
           std::ranges::all_of(host, [&](char c) { return alnum(c) || c == '.' || c == '-'; });
}

/* The loopback host, in any case and under any of its subdomains: `localhost` and everything below it are reserved
   for the loopback (RFC 6761), so a name of this shape is this host whatever a resolver would answer. */
bool is_localhost(std::string_view host) {
    constexpr std::string_view suffix = ".localhost";
    return iequals(host, "localhost") ||
           (host.size() > suffix.size() && iequals(host.substr(host.size() - suffix.size()), suffix));
}

/* The IPv4 space a request may be made to: everything outside the ranges that are not globally routable — the "this"
   network, the private and the carrier-grade private, the loopback, the link-local a metadata proxy lives in, the
   IETF's protocol assignments, the benchmarking range, and the multicast and reserved space from 224 up. The fourth
   octet is no part of it: the widest range here is /8 and the narrowest /24. */
bool is_globally_routable_ipv4(int a, int b, int c) {
    const bool not_routable = a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && b >= 64 && b <= 127) ||
                              (a == 169 && b == 254) || (a == 172 && b >= 16 && b <= 31) ||
                              (a == 192 && (b == 168 || (b == 0 && c == 0))) || (a == 198 && b >= 18 && b <= 19);
    return !not_routable;
}

bool is_digits(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}

/* A host whose every label is a decimal number: a resolver reads it as an address in some spelling, so the rule reads
   it as one too. */
bool is_numeric_host(std::string_view host) {
    return std::ranges::all_of(host | std::views::split('.'),
                               [](const auto& label) { return is_digits({label.begin(), label.end()}); });
}

/* One label as the octet of a dotted quad: the whole label, 0 to 255, and no leading zero — `01` is octal to a
   resolver, and `0177.0.0.1` is the loopback. */
bool read_octet(std::string_view label, int& value) {
    if (label.size() > 1 && label.front() == '0') return false;
    const auto [end, ec] = std::from_chars(label.data(), label.data() + label.size(), value);
    return ec == std::errc{} && end == label.data() + label.size() && value >= 0 && value <= 255;
}

/* A numeric host is kept only as the four-octet spelling, inside the routable space. Every other spelling — `127.1`,
   `2130706433`, `1.2.3`, a fifth octet, an octet past 255 — is refused: a resolver would still reach an address by
   it, and which one is the resolver's decision, not this rule's. */
bool is_public_ipv4_literal(std::string_view host) {
    std::array<int, 4> octets{};
    /* A cursor over the octets, in pointers to the array's data: an std::array iterator is a pointer on some standard
       libraries and a class on others (MSVC's), so it is never named or converted to a pointer here. */
    int* next = octets.data();
    const int* const end = next + octets.size();
    for (const auto& label : host | std::views::split('.')) {
        if (next == end || !read_octet({label.begin(), label.end()}, *next)) return false;
        ++next;
    }
    if (next != end) return false;
    return is_globally_routable_ipv4(std::get<0>(octets), std::get<1>(octets), std::get<2>(octets));
}

/* The port half of an authority: decimal digits only, the whole text, in 1-65535. */
bool is_port(std::string_view text) {
    int port = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), port);
    return ec == std::errc{} && end == text.data() + text.size() && port >= 1 && port <= 65535;
}

} // namespace

std::expected<WebUrl, std::string> WebUrl::parse(std::string_view text) {
    if (!has_no_space_or_control(text)) return std::unexpected(std::string{kWebUrlRule});
    const auto separator = text.find("://");
    if (separator == std::string_view::npos || !iequals(text.substr(0, separator), "https")) {
        return std::unexpected(std::string{kWebUrlRule});
    }
    /* A fragment is dropped rather than refused: a server never sees it, and an address pasted from a browser often
       carries one. */
    auto rest = text.substr(separator + std::string_view{"://"}.size());
    rest = rest.substr(0, rest.find('#'));
    /* The authority is everything before the path, and userinfo can only be there: a password in it would be a
       credential in an address the store keeps. */
    const auto authority_end = rest.find_first_of("/?");
    const auto authority = rest.substr(0, authority_end);
    const auto path = authority_end == std::string_view::npos ? std::string_view{} : rest.substr(authority_end);
    std::string_view host = authority;
    std::string_view port;
    bool has_port = false;
    /* One colon, the one before the port: a host with a colon in it is an IPv6 literal, which this rule does not
       name. */
    if (const auto colon = authority.rfind(':'); colon != std::string_view::npos) {
        host = authority.substr(0, colon);
        port = authority.substr(colon + 1);
        has_port = true;
    }
    /* The one refusal: a userinfo, a host that is not a name or a port that is not a port; the loopback host; and a
       numeric host that is not a public IPv4 literal — the host's own network, reachable under a public scheme. The
       text is never in the message. A name that is no literal but resolves to a private address passes here and is
       refused by the transport at connect, on the address it resolved to. */
    if (authority.contains('@') || !is_named_host(host) || (has_port && !is_port(port)) || is_localhost(host) ||
        (is_numeric_host(host) && !is_public_ipv4_literal(host))) {
        return std::unexpected(std::string{kWebUrlRule});
    }
    const std::string origin = "https://" + std::string{authority};
    /* Handed to both clauses by copy, never moved out of one: MSVC evaluates the two initializer clauses in the
       opposite order, so moving `origin` in the second emptied it before the first concatenated it — the address
       came back as its path alone, and every configured feed was read as a page instead of as a feed. */
    return WebUrl{origin + std::string{path}, origin, std::string{host}};
}

} // namespace aw::smlq_sfw::core::web
