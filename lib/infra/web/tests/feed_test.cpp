/** @file feed_test.cpp The feed scan: RSS 2.0 and Atom items out of their XML — title, link and content by preference,
   entities and CDATA decoded — the item cap, and a body that is no feed */

#include "feed.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::web {

namespace {

constexpr std::string_view kRss = R"(<?xml version="1.0" encoding="UTF-8"?>
<rss version="2.0" xmlns:content="http://purl.org/rss/1.0/modules/content/" xmlns:dc="http://purl.org/dc/elements/1.1/">
<channel>
<title>Channel title</title>
<link>https://example.com/</link>
<description>Channel description</description>
<item>
  <title>First &amp; foremost</title>
  <link>https://example.com/posts/1</link>
  <guid isPermaLink="false">urn:example:1</guid>
  <pubDate>Mon, 01 Dec 2025 10:00:00 GMT</pubDate>
  <description>&lt;p&gt;A short summary.&lt;/p&gt;</description>
  <content:encoded><![CDATA[<p>The <b>full</b> content & more.</p>]]></content:encoded>
</item>
<item>
  <title>Second: only a summary</title>
  <link>https://example.com/posts/2?a=1&amp;b=2</link>
  <description>Plain summary with an entity &mdash; and a stray &lt;tag&gt;.</description>
</item>
<item>
  <title><![CDATA[Third, CDATA title]]></title>
  <link>https://example.com/posts/3</link>
</item>
<!-- a comment between items -->
<item><title>Fourth</title></item>
</channel>
</rss>)";

constexpr std::string_view kAtom = R"(<?xml version="1.0" encoding="utf-8"?>
<feed xmlns="http://www.w3.org/2005/Atom">
<title>Feed title</title>
<link rel="self" href="https://example.org/feed.atom"/>
<link rel="alternate" href="https://example.org/"/>
<updated>2025-12-01T10:00:00Z</updated>
<entry>
  <title type="html">An &lt;em&gt;HTML&lt;/em&gt; title</title>
  <link rel="self" href="https://example.org/posts/1.atom"/>
  <link href="https://example.org/posts/1"/>
  <id>urn:example:1</id>
  <updated>2025-12-01T10:00:00Z</updated>
  <summary>A summary</summary>
  <content type="html">&lt;p&gt;The content &lt;strong&gt;wins&lt;/strong&gt;.&lt;/p&gt;</content>
</entry>
<entry>
  <title>Only a summary</title>
  <link rel="alternate" href="https://example.org/posts/2"/>
  <summary>Just this.</summary>
</entry>
</feed>)";

} // namespace

/* Pins docs/EVENT_FLOW.md § A web document: an RSS 2.0 channel's items, the first as listed, each with its title, its
   link and its content — the full `content:encoded` over the `description` — entities and CDATA decoded. */
TEST_CASE("web: an RSS 2.0 feed yields its items with the full content preferred over the summary", "[web]") {
    const auto items = parse_feed(kRss);
    REQUIRE(items);
    REQUIRE(items->size() == 4);
    CHECK(items->at(0).title == "First & foremost");
    CHECK(items->at(0).link == "https://example.com/posts/1");
    CHECK(items->at(0).html == "<p>The <b>full</b> content & more.</p>");
    CHECK(items->at(1).title == "Second: only a summary");
    CHECK(items->at(1).link == "https://example.com/posts/2?a=1&b=2");
    CHECK(items->at(1).html == "Plain summary with an entity — and a stray <tag>.");
    CHECK(items->at(2).title == "Third, CDATA title");
    CHECK(items->at(2).html.empty());
    /* An item with a title and nothing else is still an item: the title is its document. */
    CHECK(items->at(3).title == "Fourth");
    CHECK(items->at(3).link.empty());
    /* The channel's own title and link are no item. */
    for (const auto& item : *items)
        CHECK(!(item.title == "Channel title"));
}

/* Pins the same section for Atom: entries, the `link` whose rel is none or `alternate` over the self link, the typed
   HTML title and content decoded, and the content over the summary. */
TEST_CASE("web: an Atom feed yields its entries with the alternate link and the content over the summary", "[web]") {
    const auto items = parse_feed(kAtom);
    REQUIRE(items);
    REQUIRE(items->size() == 2);
    CHECK(items->at(0).title == "An <em>HTML</em> title");
    CHECK(items->at(0).link == "https://example.org/posts/1");
    CHECK(items->at(0).html == "<p>The content <strong>wins</strong>.</p>");
    CHECK(items->at(1).link == "https://example.org/posts/2");
    CHECK(items->at(1).html == "Just this.");
}

/* A body that ends inside an item — a fetch cut short — yields the items closed before it and no half one: an item is
   made at its close tag or not at all. */
TEST_CASE("web: an item cut before its close is no item", "[web]") {
    constexpr std::string_view marker = "<item><title>Four";
    const auto cut = kRss.substr(0, kRss.find(marker) + marker.size());
    const auto items = parse_feed(cut);
    REQUIRE(items);
    REQUIRE(items->size() == 3);
    CHECK(items->at(2).title == "Third, CDATA title");
}

/* A feed with more items than a poll reads yields the first kMaxFeedItems and no more; a body that is not a feed —
   an HTML page, a JSON document, an empty one — is refused by name. */
TEST_CASE("web: a feed yields at most the contract's items, and a body that is no feed is refused", "[web]") {
    std::string many = "<rss><channel>";
    for (int i = 0; i < 60; ++i)
        many += "<item><title>Item " + std::to_string(i) + "</title><link>https://e.com/" + std::to_string(i) +
                "</link></item>";
    many += "</channel></rss>";
    const auto items = parse_feed(many);
    REQUIRE(items);
    REQUIRE(items->size() == core::web::kMaxFeedItems);
    CHECK(items->back().title == "Item 49");

    for (const char* body : {"<html><body><p>A page</p></body></html>", "{\"json\": true}", "", "<rss",
                             "<feed xmlns=\"http://www.w3.org/2005/Atom\"><title>no entries</title>"}) {
        const auto not_a_feed = parse_feed(body);
        if (std::string_view{body}.starts_with("<feed")) {
            /* An Atom feed with no entry is a feed with no items, not a refusal. */
            REQUIRE(not_a_feed);
            CHECK(not_a_feed->empty());
        } else {
            INFO(body);
            REQUIRE(!not_a_feed);
            CHECK(not_a_feed.error() == "not an RSS or Atom feed");
        }
    }
    /* A feed in another encoding is refused as a page would be. */
    const auto foreign = parse_feed("<rss><channel><item><title>\xCF\xF0\xE8\xE2\xE5\xF2, \xEA\xE0\xEA "
                                    "\xE4\xE5\xEB\xE0</title></item></channel></rss>");
    REQUIRE(!foreign);
    CHECK(foreign.error() == "the feed is not UTF-8 text");
}

} // namespace aw::smlq_sfw::infra::web
