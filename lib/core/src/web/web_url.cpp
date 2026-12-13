/** @file web_url.cpp WebUrl::parse — the address rule of the Web phase: the scheme, the authority and its port, the
    path and the query kept as written, and the fragment dropped */

#include "core/web/web_url.hpp"

#include <algorithm>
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
    if (authority.contains('@') || !is_named_host(host) || (has_port && !is_port(port))) {
        return std::unexpected(std::string{kWebUrlRule});
    }
    const std::string origin = "https://" + std::string{authority};
    /* Handed to both clauses by copy, never moved out of one: MSVC evaluates the two initializer clauses in the
       opposite order, so moving `origin` in the second emptied it before the first concatenated it — the address
       came back as its path alone, and every configured feed was read as a page instead of as a feed. */
    return WebUrl{origin + std::string{path}, origin, std::string{host}};
}

} // namespace aw::smlq_sfw::core::web
