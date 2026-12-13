/** @file web_url_test.cpp The Web phase's one address rule: what a public HTTPS address is, what the key keeps and the
    rule drops, and every shape that is refused by the rule alone and never by the text */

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

    /* Every shape the rule refuses, each with the rule alone as its reason — never the text, which may carry a
       credential in its userinfo or its query. */
    for (const char* address :
         {"http://example.com", "ftp://example.com/file", "example.com", "/feed", "https://", "https://:8443/",
          "https://u:secret@example.com/", "https://example.com:0/", "https://example.com:65536/",
          "https://example.com:x/", "https://example.com:/", "https://[::1]/", "https://exa mple.com/",
          "https://example.com/a\nb", "https://example.com/a\tb", "https://example.com:8443:1/", "https://exa_mple.com",
          "https://-example.com"}) {
        INFO(address);
        auto bad = WebUrl::parse(address);
        REQUIRE(!bad);
        REQUIRE(bad.error() == kRule);
        REQUIRE(!bad.error().contains("secret"));
    }
}

} // namespace aw::smlq_sfw::core::web
