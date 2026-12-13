/** @file feed.cpp parse_feed — the tag-level scan of a feed: the root that says RSS or Atom, each item's title, link and
    content by their local names, entities and CDATA decoded, nested markup dropped; the first kMaxFeedItems items */

#include "feed.hpp"

#include "html_text.hpp"
#include "markup.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::web {

namespace {

using markup::attribute_lists;
using markup::attribute_value;
using markup::attributes;
using markup::starts_with_at;
using markup::tag_end;
using markup::tag_name;

/* The elements of an item a document is made of, by local name — after a namespace prefix, so `content:encoded`
   is `encoded`. */
enum class Field : std::uint8_t { none, title, link, description, encoded, summary, content, id };

constexpr auto kFieldNames =
    std::to_array<std::string_view>({"", "title", "link", "description", "encoded", "summary", "content", "id"});
constexpr std::size_t kFieldCount = kFieldNames.size();

/* The local name of an XML element: after the colon of a namespace prefix. */
std::string_view local_name(std::string_view name) {
    const auto colon = name.rfind(':');
    return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

Field field_of(std::string_view name) {
    const auto local = local_name(name);
    for (std::size_t index = 1; index < kFieldCount; ++index) {
        if (kFieldNames.at(index) == local) return static_cast<Field>(index);
    }
    return Field::none;
}

/* The elements the item's content is read from, by the preference a feed reader gives them: the full content over a
   summary, and RSS's `content:encoded` over Atom's `content`. */
constexpr std::array kContentPreference{Field::encoded, Field::content, Field::description, Field::summary};

struct Item {
    std::string title;
    std::string link;
    std::string id;
    std::array<std::string, kFieldCount> by_field{};

    void take(Field field, std::string value) {
        switch (field) {
        case Field::title:
            title = std::move(value);
            break;
        case Field::link:
            if (link.empty()) link = std::move(value);
            break;
        case Field::id:
            id = std::move(value);
            break;
        case Field::none:
            break;
        default:
            by_field.at(static_cast<std::size_t>(field)) = std::move(value);
            break;
        }
    }

    /* The item's content by the preference above, entities decoded and still HTML. */
    [[nodiscard]] std::string html() const {
        for (const auto field : kContentPreference) {
            const auto& candidate = by_field.at(static_cast<std::size_t>(field));
            if (!candidate.empty()) return candidate;
        }
        return {};
    }
};

/* The text of one element: CDATA sections as they are, nested tags dropped, entities decoded, UTF-8 validated. */
std::string xml_text(std::string_view raw, std::size_t& replaced) {
    std::string out;
    for (std::size_t i = 0; i < raw.size();) {
        if (raw.at(i) != '<') {
            auto end = raw.find('<', i);
            if (end == std::string_view::npos) end = raw.size();
            out.append(plain_utf8(raw.substr(i, end - i), replaced));
            i = end;
        } else if (starts_with_at(raw, i, "<![CDATA[")) {
            const auto end = raw.find("]]>", i + 9);
            const auto stop = end == std::string_view::npos ? raw.size() : end;
            out.append(raw.substr(i + 9, stop - i - 9));
            i = end == std::string_view::npos ? raw.size() : end + 3;
        } else if (starts_with_at(raw, i, "<!--")) {
            const auto end = raw.find("-->", i + 4);
            i = end == std::string_view::npos ? raw.size() : end + 3;
        } else {
            const auto end = tag_end(raw, i);
            i = end == std::string_view::npos ? raw.size() : end + 1;
        }
    }
    return out;
}

/* Where a `<!` or `<?` construct that starts at `at` ends: a CDATA section at its `]]>`, a comment at its `-->`,
   anything else — the XML declaration, a doctype — at its `>`. */
std::size_t special_end(std::string_view body, std::size_t at) {
    const auto close = [&](std::string_view marker, std::size_t from) {
        const auto end = body.find(marker, from);
        return end == std::string_view::npos ? body.size() : end + marker.size();
    };
    if (starts_with_at(body, at, "<![CDATA[")) return close("]]>", at + 9);
    if (starts_with_at(body, at, "<!--")) return close("-->", at + 4);
    const auto end = tag_end(body, at);
    return end == std::string_view::npos ? body.size() : end + 1;
}

/* The document's first element, lower-cased: past the byte-order mark, the XML declaration and the doctype. Empty
   when the document has none that closes. */
std::string root_name(std::string_view body) {
    const auto start = starts_with_at(body, 0, "\xEF\xBB\xBF") ? std::size_t{3} : std::size_t{0};
    for (auto i = start; i < body.size() && i < 1024; ++i) {
        if (body.at(i) != '<') continue;
        if (tag_end(body, i) == std::string_view::npos) return {};
        const auto next = i + 1 < body.size() ? body.at(i + 1) : '\0';
        if (next == '?' || next == '!') {
            i = tag_end(body, i);
            continue;
        }
        return tag_name(body, i + 1);
    }
    return {};
}

} // namespace

std::expected<std::vector<FeedItem>, std::string> parse_feed(std::string_view body) {
    const auto root = root_name(body);
    std::string_view item_tag;
    if (root == "rss") {
        item_tag = "item";
    } else if (root == "feed") {
        item_tag = "entry";
    } else {
        return std::unexpected("not an RSS or Atom feed");
    }
    std::vector<FeedItem> items;
    std::size_t replaced = 0;
    bool in_item = false;
    int depth = 0;
    Field field = Field::none;
    int field_depth = 0;
    std::size_t capture_start = 0;
    Item current;
    for (std::size_t i = 0; i < body.size();) {
        if (body.at(i) != '<') {
            const auto end = body.find('<', i);
            i = end == std::string_view::npos ? body.size() : end;
            continue;
        }
        const auto next = i + 1 < body.size() ? body.at(i + 1) : '\0';
        if (next == '?' || next == '!') {
            /* The XML declaration, a doctype, a comment — or, inside an item's content, a CDATA section, which
             the capture takes as text and the loop steps over whole. */
            i = special_end(body, i);
            continue;
        }
        const auto end = tag_end(body, i);
        if (end == std::string_view::npos) break;
        const std::string_view tag = body.substr(i, end - i + 1);
        if (next == '/') {
            const auto name = tag_name(body, i + 2);
            if (in_item) {
                if (field != Field::none && field_of(name) == field && --field_depth == 0) {
                    current.take(field, xml_text(body.substr(capture_start, i - capture_start), replaced));
                    field = Field::none;
                }
                if (--depth < 0) {
                    in_item = false;
                    FeedItem made{current.title, current.link, current.html()};
                    if (!made.title.empty() || !made.html.empty()) {
                        items.push_back(std::move(made));
                        if (items.size() == core::web::kMaxFeedItems) break;
                    }
                }
            }
            i = end + 1;
        } else if (std::isalpha(static_cast<unsigned char>(next)) != 0) {
            const auto name = tag_name(body, i + 1);
            const bool self_closing = tag.ends_with("/>");
            if (!in_item) {
                if (name == item_tag && !self_closing) {
                    in_item = true;
                    depth = 0;
                    current = Item{};
                }
            } else if (self_closing) {
                /* Atom's `<link href="…" />`: an empty element, read from its attribute; `rel` of none or
                   `alternate` is the item's own address. */
                if (depth == 0 && field == Field::none && field_of(name) == Field::link) {
                    const auto attrs = attributes(tag);
                    if (attribute_value(attrs, "rel").empty() || attribute_lists(attrs, "rel", "alternate")) {
                        current.take(Field::link, attribute_value(attrs, "href"));
                    }
                }
            } else {
                ++depth;
                if (depth == 1 && field == Field::none) {
                    field = field_of(name);
                    field_depth = 1;
                    capture_start = end + 1;
                } else if (field != Field::none && field_of(name) == field) {
                    ++field_depth;
                }
            }
            i = end + 1;
        } else {
            ++i;
        }
    }
    /* A body past the UTF-8 check is a feed in another encoding, refused as a page would be: more than a few bytes
       replaced, and more than one percent of the items' text. */
    std::size_t points = 0;
    for (const auto& item : items)
        points += item.title.size() + item.link.size() + item.html.size();
    const bool foreign = replaced > 3 && replaced * 100 > points;
    if (foreign) return std::unexpected("the feed is not UTF-8 text");
    return items;
}

} // namespace aw::smlq_sfw::infra::web
