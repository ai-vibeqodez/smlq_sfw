/** @file public_address_test.cpp The open-socket callback's decision: which IPv4 and IPv6 addresses are public — every
    range that is not, in both families, the two IPv4 spellings inside IPv6, and the branches that fail closed — pinned
    on the layout libcurl hands over, without a socket */

#include "public_address.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace aw::smlq_sfw::infra::http {

namespace {

using Bytes = std::array<std::uint8_t, 16>;

/* The two spellings of an IPv4 address inside IPv6: the mapped one (`::ffff:a.b.c.d`, what a dual-stack socket hands
   over) and the deprecated compatible one (`::a.b.c.d`). */
[[nodiscard]] constexpr Bytes mapped(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    return Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, a, b, c, d};
}
[[nodiscard]] constexpr Bytes compatible(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    return Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, a, b, c, d};
}

/* What libcurl hands the open-socket callback: its public curl_sockaddr at the head of a buffer large enough for a
   whole sockaddr_in6. The header is a real curl_sockaddr, so nothing here is cast into one; the address behind it is
   laid out byte for byte, because the transport reads it by offset and is pinned on that layout rather than on a
   struct a platform's headers happened to define. */
struct Buffer final {
    curl_sockaddr head{};
    /* An IPv6 address's second half and its scope id: what a sockaddr_in6 holds past sockaddr's own sixteen bytes. */
    std::array<std::uint8_t, 12> rest{};
};
static_assert(sizeof(sockaddr) == 16);
static_assert(offsetof(Buffer, rest) == sizeof(curl_sockaddr));

/* A sockaddr_in (sixteen bytes) or a sockaddr_in6 (twenty-eight) as the bytes of its layout: the family and the port
   first, the flow label an IPv6 address has ahead of it, the address itself, and the scope id after it. */
using Layout = std::array<std::uint8_t, 28>;

[[nodiscard]] Layout layout_of(std::uint16_t family, const std::uint8_t* address, std::size_t length) {
    Layout out{};
    std::memcpy(out.data(), &family, sizeof(family));
    /* IPv4: the address follows the port, at offset 4. IPv6: a four-byte flow label sits between, at 4, the address
       at 8. */
    const std::size_t offset = family == AF_INET6 ? 8 : 4;
    std::memcpy(out.data() + offset, address, length);
    return out;
}

class HandedAddress final {
public:
    HandedAddress(int family, unsigned int addrlen) {
        buffer_.head.family = family;
        buffer_.head.socktype = SOCK_STREAM;
        /* IPPROTO_TCP, spelled as its number: the POSIX header that names it is netinet/in.h, which curl/curl.h does
           not bring, and this file compiles on both hosts. */
        buffer_.head.protocol = 6;
        buffer_.head.addrlen = addrlen;
    }

    void ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
        const std::array<std::uint8_t, 4> address{a, b, c, d};
        const auto layout = layout_of(AF_INET, address.data(), address.size());
        std::memcpy(&buffer_.head.addr, layout.data(), sizeof(sockaddr));
    }

    void ipv6(const Bytes& address) {
        const auto layout = layout_of(AF_INET6, address.data(), address.size());
        std::memcpy(&buffer_.head.addr, layout.data(), sizeof(sockaddr));
        std::memcpy(buffer_.rest.data(), layout.data() + sizeof(sockaddr), buffer_.rest.size());
    }

    [[nodiscard]] bool is_public() const { return is_public_address(buffer_.head); }

private:
    Buffer buffer_{};
};

/* `a.b.c.x`, the INFO of a range pinned by its first three octets. */
[[nodiscard]] std::string spelled(const std::array<std::uint8_t, 3>& address) {
    const auto& [a, b, c] = address;
    return fmt::format("{}.{}.{}.x", a, b, c);
}

/* `a.b.c.d`. */
[[nodiscard]] std::string spelled(const std::array<std::uint8_t, 4>& address) {
    const auto& [a, b, c, d] = address;
    return fmt::format("{}.{}.{}.{}", a, b, c, d);
}

/* The IPv4 address an IPv6 spelling carries, as `a.b.c.d`. */
[[nodiscard]] std::string carried(const Bytes& address) {
    return spelled(std::array<std::uint8_t, 4>{std::get<12>(address), std::get<13>(address), std::get<14>(address),
                                               std::get<15>(address)});
}

} // namespace

/* Pins docs/LLM.md § The transport, "a request that asks for it refuses a non-public address at connect — the IPv4
   ranges the address rule refuses as literals, and the IPv6 ranges that are the connect gate's own". Every range
   outside the globally routable IPv4 space, by its first three octets; the first public one on either side of each is
   kept. */
TEST_CASE("http: an IPv4 address is public only outside the ranges that are not globally routable", "[http]") {
    for (const auto& address : {std::array<std::uint8_t, 3>{0, 0, 0},
                                {10, 0, 0},
                                {100, 64, 0},
                                {100, 127, 255},
                                {127, 0, 0},
                                {169, 254, 0},
                                {172, 16, 0},
                                {172, 31, 255},
                                {192, 0, 0},
                                {192, 168, 0},
                                {198, 18, 0},
                                {198, 19, 255},
                                {224, 0, 0},
                                {239, 255, 255},
                                {240, 0, 0},
                                {255, 255, 255}}) {
        INFO(spelled(address));
        const auto& [a, b, c] = address;
        CHECK_FALSE(is_public_ipv4(a, b, c));
    }
    for (const auto& address : {std::array<std::uint8_t, 3>{1, 0, 0},
                                {1, 1, 1},
                                {8, 8, 8},
                                {9, 255, 255},
                                {11, 0, 0},
                                {100, 63, 255},
                                {100, 128, 0},
                                {126, 255, 255},
                                {128, 0, 0},
                                {169, 253, 255},
                                {169, 255, 0},
                                {172, 15, 255},
                                {172, 32, 0},
                                {192, 0, 1},
                                {192, 0, 2},
                                {192, 167, 255},
                                {192, 169, 0},
                                {198, 17, 255},
                                {198, 20, 0},
                                {223, 255, 255}}) {
        INFO(spelled(address));
        const auto& [a, b, c] = address;
        CHECK(is_public_ipv4(a, b, c));
    }
    /* The fourth octet is no part of the decision: the ranges are /8, /10, /12, /16, /24 and /15. */
    CHECK_FALSE(is_public_ipv4(10, 1, 2));
    CHECK_FALSE(is_public_ipv4(100, 64, 1));
    CHECK_FALSE(is_public_ipv4(192, 0, 0));
    CHECK(is_public_ipv4(1, 2, 3));
    CHECK(is_public_ipv4(192, 0, 1));
}

/* Pins the same sentence: the unspecified and the loopback address, the unique-local, the link-local, the site-local
   and the multicast space are refused, a global unicast address is kept, and the two IPv4 spellings inside IPv6 are
   judged as the IPv4 they carry. */
TEST_CASE("http: an IPv6 address is public unless it is unspecified, loopback, unique-local, link-local, site-local or "
          "multicast",
          "[http]") {
    /* :: and ::1. */
    CHECK_FALSE(is_public_ipv6(Bytes{}));
    CHECK_FALSE(is_public_ipv6(Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
    /* fc00::/7, the private space, at its first and its last address. */
    CHECK_FALSE(is_public_ipv6(Bytes{0xfc, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
    CHECK_FALSE(is_public_ipv6(
        Bytes{0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
    /* fe80::/10, the link-local space, and fec0::/10, the deprecated site-local one. */
    CHECK_FALSE(is_public_ipv6(Bytes{0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
    CHECK_FALSE(is_public_ipv6(
        Bytes{0xfe, 0xbf, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
    CHECK_FALSE(is_public_ipv6(Bytes{0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
    CHECK_FALSE(is_public_ipv6(
        Bytes{0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
    /* ff00::/8, the multicast space. */
    CHECK_FALSE(is_public_ipv6(Bytes{0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
    CHECK_FALSE(is_public_ipv6(
        Bytes{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
    /* Global unicast: two public resolvers. */
    CHECK(is_public_ipv6(Bytes{0x20, 0x01, 0x48, 0x60, 0x48, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0x88, 0x88}));
    CHECK(is_public_ipv6(Bytes{0x26, 0x06, 0x47, 0, 0x47, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x11}));
    /* The list is of ranges, not of the global-unicast space: the address just outside one is admitted. */
    CHECK(is_public_ipv6(
        Bytes{0xfb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
    CHECK(is_public_ipv6(Bytes{0xfe, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));

    /* The mapped and the compatible spelling are the IPv4 they carry. */
    for (const auto& address :
         {mapped(127, 0, 0, 1), mapped(10, 1, 2, 3), mapped(169, 254, 169, 254), mapped(192, 168, 1, 1),
          mapped(0, 0, 0, 0), mapped(224, 0, 0, 1), mapped(255, 255, 255, 255), compatible(127, 0, 0, 1),
          compatible(10, 1, 2, 3), compatible(0, 0, 0, 0), compatible(224, 0, 0, 1)}) {
        INFO(carried(address));
        CHECK_FALSE(is_public_ipv6(address));
    }
    CHECK(is_public_ipv6(mapped(1, 1, 1, 1)));
    CHECK(is_public_ipv6(mapped(192, 0, 1, 1)));
    CHECK(is_public_ipv6(compatible(1, 1, 1, 1)));
    /* The mapped spelling is recognised by its whole prefix: `ffff` later in the address is only part of an address
       that stays what its first bytes say — here a unique-local one. */
    CHECK_FALSE(is_public_ipv6(Bytes{0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 1, 1, 1, 1}));
}

/* Pins docs/LLM.md § The transport, "read by family and by the length libcurl vouches for": a loopback, an RFC 1918, a
   link-local and an unspecified address are refused in both families, a public one is admitted, and a family that is
   neither — or an address shorter than the bytes read — fails closed. */
TEST_CASE("http: the open-socket callback judges the address libcurl hands it by family and by its length", "[http]") {
    constexpr unsigned int v4 = 16;    /* sizeof sockaddr_in */
    constexpr unsigned int v6len = 28; /* sizeof sockaddr_in6 */
    for (const auto& address : {std::array<std::uint8_t, 4>{127, 0, 0, 1},
                                {10, 1, 2, 3},
                                {172, 16, 0, 1},
                                {192, 168, 1, 1},
                                {169, 254, 169, 254},
                                {0, 0, 0, 0},
                                {100, 64, 0, 1},
                                {224, 0, 0, 1}}) {
        INFO(spelled(address));
        const auto& [a, b, c, d] = address;
        HandedAddress handed{AF_INET, v4};
        handed.ipv4(a, b, c, d);
        CHECK_FALSE(handed.is_public());
    }
    HandedAddress public_v4{AF_INET, v4};
    public_v4.ipv4(1, 1, 1, 1);
    CHECK(public_v4.is_public());

    for (const auto& address :
         {Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},       /* ::1, the loopback */
          Bytes{0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},    /* fd00::/8, the unique-local space */
          Bytes{0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}, /* fe80::/10, the link-local space */
          Bytes{},                                                     /* ::, the unspecified address */
          mapped(10, 1, 2, 3), compatible(127, 0, 0, 1)}) {
        HandedAddress handed{AF_INET6, v6len};
        handed.ipv6(address);
        CHECK_FALSE(handed.is_public());
    }
    HandedAddress public_v6{AF_INET6, v6len};
    public_v6.ipv6(Bytes{0x26, 0x06, 0x47, 0, 0x47, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x11});
    CHECK(public_v6.is_public());

    /* A family that is neither — a Unix socket here — is refused whatever bytes follow. */
    HandedAddress unix_socket{AF_UNIX, v4};
    unix_socket.ipv4(1, 1, 1, 1);
    CHECK_FALSE(unix_socket.is_public());

    /* An address shorter than the bytes the decision reads is refused, public bytes or not. */
    HandedAddress short_v4{AF_INET, 7};
    short_v4.ipv4(1, 1, 1, 1);
    CHECK_FALSE(short_v4.is_public());
    HandedAddress short_v6{AF_INET6, 23};
    short_v6.ipv6(Bytes{0x26, 0x06, 0x47, 0, 0x47, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x11});
    CHECK_FALSE(short_v6.is_public());
    HandedAddress none{AF_INET, 0};
    none.ipv4(1, 1, 1, 1);
    CHECK_FALSE(none.is_public());
}

} // namespace aw::smlq_sfw::infra::http
