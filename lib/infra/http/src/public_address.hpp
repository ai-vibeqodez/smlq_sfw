/** @file public_address.hpp Whether the address libcurl is about to open a socket to is a public one: the open-socket
    callback's decision, split out pure so the boundary is pinned without a socket. */

#ifndef INFRA_HTTP_PUBLIC_ADDRESS_HPP
#define INFRA_HTTP_PUBLIC_ADDRESS_HPP

/* Private to the transport. A request that refuses non-public addresses hands libcurl an open-socket callback, and
   this is what the callback asks of every address the name resolved to: a loopback, a private, a link-local or an
   unspecified one gets CURL_SOCKET_BAD, so the host's own network is never connected to, whatever the name was. The
   decision is made on the address about to be dialled and never on the name, which can resolve one way when it is read
   and another when it is used. The IPv4 list is the web address rule's own (core::web::WebUrl), so a literal and the
   address a name resolved to are held to one rule; the table is written out here and not taken from core::web,
   because the transport belongs to no one client. */

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <utility>

namespace aw::smlq_sfw::infra::http {

/* The IPv4 space outside the ranges that are not globally routable — the "this" network, the private and the
   carrier-grade private, the loopback, the link-local a metadata proxy lives in, the IETF's protocol assignments,
   the benchmarking range, and the multicast and reserved space from 224 up. The fourth octet is no part of it: the
   widest range here is /8 and the narrowest /24. */
[[nodiscard]] constexpr bool is_public_ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c) noexcept {
    const bool not_routable = a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && b >= 64 && b <= 127) ||
                              (a == 169 && b == 254) || (a == 172 && b >= 16 && b <= 31) ||
                              (a == 192 && (b == 168 || (b == 0 && c == 0))) || (a == 198 && b >= 18 && b <= 19);
    return !not_routable;
}

/* The sixteen bytes of an IPv6 address, network order. Refused: the unspecified address and the loopback one, the
   unique-local space (fc00::/7), the link-local one (fe80::/10) with the deprecated site-local one beside it
   (fec0::/10), and the multicast space (ff00::/8). The two spellings of an IPv4 address inside IPv6 — the mapped one
   (`::ffff:a.b.c.d`, what a dual-stack socket hands over) and the deprecated compatible one (`::a.b.c.d`) — are judged
   as the IPv4 they carry, which is also where `::` and `::1` are refused. */
[[nodiscard]] constexpr bool is_public_ipv6(const std::array<std::uint8_t, 16>& bytes) noexcept {
    const auto ten_zero = std::array<std::uint8_t, 10>{};
    const bool first_ten_zero = std::equal(ten_zero.begin(), ten_zero.end(), bytes.begin());
    const auto tenth = std::get<10>(bytes);
    const auto eleventh = std::get<11>(bytes);
    const bool ipv4_tail = first_ten_zero && ((tenth == 0 && eleventh == 0) || (tenth == 0xff && eleventh == 0xff));
    if (ipv4_tail) return is_public_ipv4(std::get<12>(bytes), std::get<13>(bytes), std::get<14>(bytes));
    const auto first = std::get<0>(bytes);
    const auto second = std::get<1>(bytes);
    if (first == 0xfc || first == 0xfd) return false;
    if (first == 0xfe && (second & 0x80U) != 0) return false;
    return first != 0xff;
}

/* Where the address sits in the two layouts and how much of it the decision reads: past the two-byte family and the
   two-byte port an IPv4 address has its four bytes; an IPv6 one sits past a four-byte flow label and is sixteen bytes
   long. */
inline constexpr unsigned int kIpv4AddressOffset = 4;
inline constexpr unsigned int kIpv4AddressEnd = 8;
inline constexpr unsigned int kIpv6AddressOffset = 8;
inline constexpr unsigned int kIpv6AddressEnd = 24;

/* What libcurl hands the open-socket callback. curl/curl.h brings `struct sockaddr` and no typed address struct —
   netinet/in.h is not among its includes on POSIX — so the bytes are read at the offsets above, from the buffer the
   callback's curl_sockaddr is the head of: libcurl passes its own Curl_sockaddr, laid out the same, over a buffer that
   holds a whole sockaddr_in6. Only as many bytes as `addrlen` vouches for are read, a family that is neither of the
   two is refused whatever follows, and an address shorter than the bytes read is refused too: the decision fails
   closed. */
[[nodiscard]] inline bool is_public_address(const curl_sockaddr& address) noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) — the C API hands an untyped sockaddr
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&address.addr);
    if (address.family == AF_INET) {
        std::array<std::uint8_t, 4> v4{};
        if (address.addrlen < kIpv4AddressEnd) return false;
        std::memcpy(v4.data(), bytes + kIpv4AddressOffset, v4.size());
        return is_public_ipv4(std::get<0>(v4), std::get<1>(v4), std::get<2>(v4));
    }
    if (address.family == AF_INET6) {
        std::array<std::uint8_t, 16> v6{};
        if (address.addrlen < kIpv6AddressEnd) return false;
        std::memcpy(v6.data(), bytes + kIpv6AddressOffset, v6.size());
        return is_public_ipv6(v6);
    }
    return false;
}

} // namespace aw::smlq_sfw::infra::http

#endif // INFRA_HTTP_PUBLIC_ADDRESS_HPP
