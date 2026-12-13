/** @file markup.hpp The tag-level primitives the page scan and the feed scan share: where a tag ends, its name, and the
    value of one of its attributes — private to the web source */

#ifndef INFRA_WEB_SRC_MARKUP_HPP
#define INFRA_WEB_SRC_MARKUP_HPP

/* Private to the web source. Both untrusted documents this module reads — a page's HTML and a feed's XML — are
   scanned tag by tag rather than parsed, so the three questions every scan asks are answered here once. Every read
   of a byte is a checked one: a document is a third party's, and a scan past its end is a bug this file cannot
   have. */

#include "html_text.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::web::markup {

inline bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

inline bool is_name_char(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return std::isalnum(byte) != 0 || c == ':' || c == '-' || c == '_' || c == '.';
}

/* Whether `marker` is what `text` holds at `at`: the starts_with of a view read from an offset, which the
   standard library of this build does not offer. */
inline bool starts_with_at(std::string_view text, std::size_t at, std::string_view marker) {
    return at <= text.size() && text.compare(at, marker.size(), marker) == 0;
}

inline std::string lowered(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

/* The `>` that closes the tag whose `<` is at `at`, past whatever a quoted attribute value holds; npos when none
   does. */
inline std::size_t tag_end(std::string_view body, std::size_t at) {
    char quote = '\0';
    for (auto i = at + 1; i < body.size(); ++i) {
        const char c = body.at(i);
        if (quote != '\0') {
            if (c == quote) quote = '\0';
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return i;
        }
    }
    return std::string_view::npos;
}

/* The name of the tag whose `<` is at the view's start — or of the close tag, whose `</` is — read from `from`,
   lower-cased; at most 32 characters, past which no element these scans know is meant. */
inline std::string tag_name(std::string_view body, std::size_t from) {
    std::string name;
    for (auto i = from; i < body.size() && is_name_char(body.at(i)) && name.size() < 32; ++i)
        name.push_back(body.at(i));
    return lowered(name);
}

/* Where the close tag of raw-text element `name` starts, searched from `from`: `</name` in any case, followed by a
   space, a slash or the tag's end — so a `</scripty` does not end a script. npos when the element is never closed. */
inline std::size_t raw_end(std::string_view body, std::size_t from, const std::string& name) {
    for (auto i = from; i + name.size() + 2 <= body.size(); ++i) {
        if (body.at(i) == '<' && body.at(i + 1) == '/' && lowered(body.substr(i + 2, name.size())) == name) {
            const auto after = i + 2 + name.size();
            const bool boundary =
                after >= body.size() || is_space(body.at(after)) || body.at(after) == '/' || body.at(after) == '>';
            if (boundary) return i;
        }
    }
    return std::string_view::npos;
}

/* The attribute text of `tag`, the whole tag from `<` to `>`: what stands between its name and its end. */
inline std::string_view attributes(std::string_view tag) {
    const auto name = tag_name(tag, 1).size();
    const bool self_closing = tag.ends_with("/>");
    const auto start = std::min(tag.size(), std::size_t{1} + name);
    return tag.substr(start, tag.size() - start - (self_closing ? 2 : 1));
}

/* The value of attribute `name` in a tag's attribute text, entities decoded: `name="..."`, `name='...'` or
   `name=...`; empty when the tag carries none. */
inline std::string attribute_value(std::string_view attrs, std::string_view name) {
    for (auto i = std::size_t{0}; i < attrs.size();) {
        while (i < attrs.size() && (is_space(attrs.at(i)) || attrs.at(i) == '/'))
            ++i;
        const auto start = i;
        while (i < attrs.size() && attrs.at(i) != '=' && !is_space(attrs.at(i)) && attrs.at(i) != '/')
            ++i;
        const auto key = lowered(attrs.substr(start, i - start));
        while (i < attrs.size() && is_space(attrs.at(i)))
            ++i;
        if (i >= attrs.size() || attrs.at(i) != '=') continue;
        ++i;
        while (i < attrs.size() && is_space(attrs.at(i)))
            ++i;
        std::string_view value;
        if (i < attrs.size() && (attrs.at(i) == '"' || attrs.at(i) == '\'')) {
            const auto quote = attrs.at(i++);
            const auto vstart = i;
            while (i < attrs.size() && attrs.at(i) != quote)
                ++i;
            value = attrs.substr(vstart, i - vstart);
            ++i;
        } else {
            const auto vstart = i;
            while (i < attrs.size() && !is_space(attrs.at(i)))
                ++i;
            value = attrs.substr(vstart, i - vstart);
        }
        if (key == name) return plain_utf8(value);
    }
    return {};
}

/* Whether attribute `name` lists `token` among its space-separated values, in any case. */
inline bool attribute_lists(std::string_view attrs, std::string_view name, std::string_view token) {
    const auto value = lowered(attribute_value(attrs, name));
    for (auto at = value.find(token); at != std::string::npos; at = value.find(token, at + token.size())) {
        const bool left = at == 0 || is_space(value.at(at - 1));
        const bool right = at + token.size() == value.size() || is_space(value.at(at + token.size()));
        if (left && right) return true;
    }
    return false;
}

} // namespace aw::smlq_sfw::infra::web::markup

#endif // INFRA_WEB_SRC_MARKUP_HPP
