/** @file web_url_test.cpp The Web phase's one address rule: what a public HTTPS address is, what the key keeps and the
    rule drops, and every shape that is refused by the rule alone and never by the text — the loopback host and the
    IPv4 space that is not globally routable among them */

#include "core/web/web_url.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace aw::smlq_sfw::core::web {

namespace {

constexpr std::string_view kRule =
    "must be an https:// URL with a DNS name or IPv4 host, an optional port 1-65535, and no userinfo, whitespace or "
    "control bytes";

} // namespace

/* Pins docs/CONFIGURATION.md § Keys, the `web.feeds` row, and docs/EVENT_FLOW.md § A web document: the address rule
   every feed, every named page and every redirect hop is held to before any request is made. */
TEST_CASE("web: a public HTTPS address is kept as written, its fragment dropped, and nothing else is one",
          "[web][e2e][E2E-WEB-02]") {
    const auto plain = WebUrl::parse("https://example.com");
    REQUIRE(plain);
    REQUIRE(plain->str() == "https://example.com");
    REQUIRE(plain->origin() == "https://example.com");
    REQUIRE(plain->host() == "example.com");

    /* The path and the query as written, the port as written, the scheme in lower case, the fragment gone: a server
       never sees the last, so two addresses differing by one are one document. */
    const auto full = WebUrl::parse("HTTPS://Feeds.Example.org:8443/rss/2024?all=1&lang=ru#top");
    REQUIRE(full);
    REQUIRE(full->str() == "https://Feeds.Example.org:8443/rss/2024?all=1&lang=ru");
    REQUIRE(full->origin() == "https://Feeds.Example.org:8443");
    REQUIRE(full->host() == "Feeds.Example.org");
    REQUIRE(*plain == *WebUrl::parse("https://example.com#"));
    REQUIRE(!(*plain == *full));

    /* A public IPv4 literal is an address like any other: here a public resolver, kept with its host as written. */
    const auto literal = WebUrl::parse("https://1.1.1.1/");
    REQUIRE(literal);
    REQUIRE(literal->str() == "https://1.1.1.1/");
    REQUIRE(literal->origin() == "https://1.1.1.1");
    REQUIRE(literal->host() == "1.1.1.1");

    /* Every shape the rule refuses, each with the rule alone as its reason — never the text, which may carry a
       credential in its userinfo or its query. The nine last are the loopback host and the IPv4 literals no request
       may ever be made to: the host's own network, reached through a public scheme. */
    for (const char* address : {"http://example.com",
                                "ftp://example.com/file",
                                "example.com",
                                "/feed",
                                "https://",
                                "https://:8443/",
                                "https://u:secret@example.com/",
                                "https://example.com:0/",
                                "https://example.com:65536/",
                                "https://example.com:x/",
                                "https://example.com:/",
                                "https://[::1]/",
                                "https://exa mple.com/",
                                "https://example.com/a\nb",
                                "https://example.com/a\tb",
                                "https://example.com:8443:1/",
                                "https://exa_mple.com",
                                "https://-example.com",
                                "https://127.0.0.1/",
                                "https://10.1.2.3/",
                                "https://172.16.0.1/",
                                "https://192.168.1.1/",
                                "https://169.254.169.254/latest",
                                "https://localhost/",
                                "https://LOCALhost./",
                                "https://0.0.0.0/",
                                "https://2130706433/"}) {
        INFO(address);
        auto bad = WebUrl::parse(address);
        REQUIRE(!bad);
        REQUIRE(bad.error() == kRule);
        REQUIRE(!bad.error().contains("secret"));
    }

    /* The loopback host under a subdomain and in any case, and a host whose labels are all digits but is not four
       decimal octets: a resolver reads each of these as an address too — `127.1` is 127.0.0.1, `0177.0.0.1` is octal —
       so the rule refuses them as it refuses the literal. */
    for (const char* address :
         {"https://Foo.localhost/", "https://LOCALHOST/", "https://LocalHost:8443/", "https://a.b.localhost/feed",
          "https://127.1/", "https://0177.0.0.1/", "https://1.2.3/", "https://1.2.3.4.5/", "https://1.2.3.256/"}) {
        INFO(address);
        auto bad = WebUrl::parse(address);
        REQUIRE(!bad);
        REQUIRE(bad.error() == kRule);
    }

    /* The parse gate's boundary, kept visible: `0x7f.0.0.1` is 127.0.0.1 to a resolver, but its labels are not all
       digits, so it stays a name here and passes — the transport refuses the address at connect
       (public_address_test.cpp and opensocket_test.cpp pin that), never the name. */
    REQUIRE(WebUrl::parse("https://0x7f.0.0.1/"));

    /* Every range of the IPv4 space that is not globally routable, at its first and its last address: the "this"
       network, the private and the carrier-grade private, the loopback, the link-local (a metadata proxy among it),
       the IETF's protocol assignments, the benchmarking range and everything from the multicast space up. */
    for (const char* address :
         {"https://0.0.0.0/",     "https://0.255.255.255/",   "https://10.0.0.0/",    "https://10.255.255.255/",
          "https://100.64.0.0/",  "https://100.127.255.255/", "https://127.0.0.0/",   "https://127.255.255.255/",
          "https://169.254.0.0/", "https://169.254.255.255/", "https://172.16.0.0/",  "https://172.31.255.255/",
          "https://192.0.0.0/",   "https://192.0.0.255/",     "https://192.168.0.0/", "https://192.168.255.255/",
          "https://198.18.0.0/",  "https://198.19.255.255/",  "https://224.0.0.0/",   "https://239.255.255.255/",
          "https://240.0.0.0/",   "https://255.255.255.255/"}) {
        INFO(address);
        auto bad = WebUrl::parse(address);
        REQUIRE(!bad);
        REQUIRE(bad.error() == kRule);
    }

    /* The first public address on either side of each refused range: kept, since the rule is a range and not a
       digit. The documentation ranges (192.0.2.0/24 and its two siblings) are public space and are kept too. */
    for (const char* address :
         {"https://1.0.0.0/", "https://9.255.255.255/", "https://11.0.0.0/", "https://100.63.255.255/",
          "https://100.128.0.0/", "https://126.255.255.255/", "https://128.0.0.0/", "https://169.253.255.255/",
          "https://169.255.0.0/", "https://172.15.255.255/", "https://172.32.0.0/", "https://192.0.1.0/",
          "https://192.0.2.1/", "https://192.167.255.255/", "https://192.169.0.0/", "https://198.17.255.255/",
          "https://198.20.0.0/", "https://223.255.255.255/"}) {
        INFO(address);
        REQUIRE(WebUrl::parse(address));
    }
}

} // namespace aw::smlq_sfw::core::web
