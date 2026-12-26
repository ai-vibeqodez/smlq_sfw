/** @file config_web_test.cpp The web section's own rules: the off switch, the feeds held to the HTTPS address rule by
    key and never echoed, the three bounds that are whole numbers, and an unknown key */

#include "core/config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fmt/core.h>

#include <string>
#include <utility>

namespace aw::smlq_sfw::core {

namespace {

/* A document whose `web` key is exactly `section`, over valid credentials. */
std::string config_json(const std::string& section) {
    return R"({"web":)" + section +
           R"(,"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})";
}

constexpr std::string_view kRule =
    "must be an https:// URL with a DNS name or IPv4 host, an optional port 1-65535, and no userinfo, whitespace or "
    "control bytes";

} // namespace

/* docs/CONFIGURATION.md § Keys, the `web.*` rows: off until the operator turns it on, the feeds as public HTTPS
   addresses, a fetch of at most 10 s and 1 MiB, and a document remembered for 60 minutes. Every refusal names the
   setting and never the value. */
TEST_CASE("config: the web section is a switch, a feed list and three bounds", "[core][config]") {
    const auto* const section =
        R"({"enabled":true,"feeds":["https://example.com/feed","https://feeds.example.org:8443/rss?all=1#top"],
            "fetch_timeout_sec":4,"max_body_bytes":2048,"dedup_minutes":30})";
    auto named = parse_config(config_json(section));
    const auto why = named ? std::string{} : named.error().message;
    INFO(why);
    REQUIRE(named);
    REQUIRE(named->web.enabled);
    REQUIRE(named->web.feeds.size() == 2);
    REQUIRE(named->web.feeds.at(0) == "https://example.com/feed");
    /* A fragment is no part of an address a server sees: the key keeps the text, the rule would drop it. */
    REQUIRE(named->web.feeds.at(1) == "https://feeds.example.org:8443/rss?all=1#top");
    REQUIRE(named->web.fetch_timeout_sec == 4U);
    REQUIRE(named->web.max_body_bytes == 2048U);
    REQUIRE(named->web.dedup_minutes == 30U);
    /* Checked whether or not web is enabled: a wrong feed is a typo now, not a surprise when it is turned on. */
    auto off = parse_config(config_json(R"({"enabled":false,"feeds":["http://example.com/feed"]})"));
    REQUIRE(!off);
    REQUIRE(off.error().message == fmt::format("web.feeds[0] {}", kRule));

    /* Every feed is held to the address rule while the document is still JSON, and the one that breaks it is named
       by its index; the reason never echoes the text, which may carry a credential. A private or loopback literal is
       refused the same way — the operator's own network is no feed source, whatever the scheme says. */
    for (const char* address :
         {"http://example.com/feed", "ftp://example.com/feed", "example.com/feed", "https://",
          "https://u:secret@example.com/", "https://example.com:0/", "https://example.com:70000/",
          "https://example.com:x/", "https://[::1]/", "https://exa mple.com/", "https://example.com/\n",
          "https://192.168.1.1/feed", "https://169.254.169.254/latest", "https://localhost/feed"}) {
        INFO(address);
        const auto document =
            config_json(R"({"feeds":["https://example.com/feed",)" + fmt::format("{:?}", address) + "]}");
        auto bad = parse_config(document);
        REQUIRE(!bad);
        REQUIRE(bad.error().code == ErrorCode::config_invalid);
        REQUIRE(bad.error().message == fmt::format("web.feeds[1] {}", kRule));
        REQUIRE(!bad.error().message.contains("secret"));
    }

    /* The three bounds are whole numbers of at least one, each inside its own type: a zero is a typo, because web's
       off switch is `enabled`. */
    for (const char* bound : {"0", "-5", "1.5", "4294967296"}) {
        INFO(bound);
        auto bad = parse_config(config_json(fmt::format(R"({{"fetch_timeout_sec":{}}})", bound)));
        REQUIRE(!bad);
        REQUIRE(bad.error().message.starts_with("web.fetch_timeout_sec"));
    }
    for (const char* bound : {"0", "-1", "2.5", "9223372036854775808"}) {
        INFO(bound);
        auto bad = parse_config(config_json(fmt::format(R"({{"max_body_bytes":{}}})", bound)));
        REQUIRE(!bad);
        REQUIRE(bad.error().message.starts_with("web.max_body_bytes"));
    }
    auto dedup = parse_config(config_json(R"({"dedup_minutes":0})"));
    REQUIRE(!dedup);
    REQUIRE(dedup.error().message.starts_with("web.dedup_minutes"));

    /* A key this build does not read is refused by its dot path. */
    auto unknown = parse_config(config_json(R"({"feed":[]})"));
    REQUIRE(!unknown);
    REQUIRE(unknown.error().message == "unknown key 'web.feed'");
}

/* The same rule for a Config built in code, which a test or a future host may do: validate_config() names the feed
   by its index and never echoes it. */
TEST_CASE("config: validate_config holds an in-code feed list to the same address rule", "[core][config]") {
    auto parsed =
        parse_config(R"({"telegram":{"api_id":1,"api_hash":"abcdef0123456789abcdef0123456789","husband_user_id":1}})");
    REQUIRE(parsed);
    Config cfg = std::move(*parsed);
    REQUIRE(validate_config(cfg).empty());
    cfg.web.feeds = {"https://example.com/feed", "http://example.com/feed"};
    REQUIRE(validate_config(cfg) == fmt::format("web.feeds[1] {}", kRule));
    cfg.web.feeds.clear();
    cfg.web.max_body_bytes = 0;
    REQUIRE(validate_config(cfg) == "web.max_body_bytes must be > 0");
}

} // namespace aw::smlq_sfw::core
