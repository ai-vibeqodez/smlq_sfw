/** @file feed.hpp parse_feed — the items of an RSS 2.0 or Atom document out of its XML: title, link and the HTML one
    item carries, the first kMaxFeedItems as listed; anything else is not a feed */

#ifndef INFRA_WEB_SRC_FEED_HPP
#define INFRA_WEB_SRC_FEED_HPP

/* Private to the web source. A feed is untrusted bytes from a third party, read only for an address the operator
   configured. This is a tag-level scan of the little XML a feed needs — the items, and inside each the few elements
   a document is made of — not a parser: entities and CDATA are decoded, comments are skipped, and the item's HTML
   goes through the page's own extraction before it is a document. */

#include "core/web/iweb_content_source.hpp"

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::web {

struct FeedItem {
    /* The item's `<title>`, entities decoded; the source strips any markup a feed put in it. */
    std::string title;
    /* The item's address as the feed wrote it: RSS `<link>` text, or the Atom `<link>` whose rel is none or
       `alternate`. Empty when the feed gives none. */
    std::string link;
    /* The item's content, entities decoded and still HTML: `content:encoded`, Atom `content`, `description` or
       `summary`, in that order of preference. */
    std::string html;
};

/* The items of a feed, or the reason the body is not one. */
[[nodiscard]] std::expected<std::vector<FeedItem>, std::string> parse_feed(std::string_view body);

} // namespace aw::smlq_sfw::infra::web

#endif // INFRA_WEB_SRC_FEED_HPP
