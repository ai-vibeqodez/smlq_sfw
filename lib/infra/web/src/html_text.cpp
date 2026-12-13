/** @file html_text.cpp The tag-level scan: comments, declarations and processing instructions dropped, raw-text elements
    skipped to their close, navigation and forms skipped by depth, the head read for its title and canonical link,
    block boundaries as lines, entities decoded, UTF-8 validated, and the text kept whole or refused */

#include "html_text.hpp"

#include "markup.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <utility>

namespace aw::smlq_sfw::infra::web {

namespace {

using markup::attribute_lists;
using markup::attribute_value;
using markup::attributes;
using markup::is_space;
using markup::lowered;
using markup::raw_end;
using markup::starts_with_at;
using markup::tag_end;
using markup::tag_name;

/* A page's `<main>` or `<article>` is its content when it holds this much text; a shorter one is a shell — a heading
   with the content outside it — and the whole body's text is kept instead. */
constexpr std::size_t kMinMainChars = 200;
/* A body is "not UTF-8 text" when more than this many of its bytes became U+FFFD and they are more than one percent
   of the text: a stray byte in a page is an editor's typo, a page in a single-byte encoding is hundreds. */
constexpr std::size_t kMinReplaced = 3;
constexpr std::size_t kMaxReplacedPercent = 1;

constexpr std::array<std::pair<std::string_view, std::string_view>, 24> kEntities{
    {{"amp", "&"},   {"lt", "<"},     {"gt", ">"},     {"quot", "\""}, {"apos", "'"},  {"nbsp", " "},
     {"laquo", "«"}, {"raquo", "»"},  {"ldquo", "“"},  {"rdquo", "”"}, {"lsquo", "‘"}, {"rsquo", "’"},
     {"mdash", "—"}, {"ndash", "–"},  {"hellip", "…"}, {"copy", "©"},  {"reg", "®"},   {"deg", "°"},
     {"euro", "€"},  {"plusmn", "±"}, {"middot", "·"}, {"times", "×"}, {"para", "§"},  {"bull", "•"}}};

/* What a tag does to the text. */
enum class Element : std::uint8_t {
    inline_,     /* nothing at its edges */
    block,       /* a line before and after */
    cell,        /* a table cell: a space */
    rawtext,     /* its content is not markup and is dropped to its close tag */
    title,       /* raw text, captured */
    head,        /* parsed, but its text is dropped */
    boilerplate, /* skipped by depth to its close tag */
    main,        /* a block, and the content region */
    link,        /* read for rel=canonical */
};

constexpr auto kBlocks = std::to_array<std::string_view>(
    {"p",          "div",     "br",      "h1",     "h2",         "h3",     "h4",    "h5",    "h6",
     "li",         "ul",      "ol",      "tr",     "table",      "thead",  "tbody", "tfoot", "section",
     "blockquote", "pre",     "hr",      "figure", "figcaption", "dl",     "dd",    "dt",    "address",
     "caption",    "details", "summary", "center", "fieldset",   "legend", "body"});
constexpr auto kCells = std::to_array<std::string_view>({"td", "th"});
constexpr auto kRawtext =
    std::to_array<std::string_view>({"script", "style", "noscript", "template", "svg", "iframe", "math", "xmp"});
constexpr auto kBoilerplate = std::to_array<std::string_view>(
    {"nav", "header", "footer", "aside", "form", "menu", "dialog", "button", "search", "select"});
constexpr auto kMain = std::to_array<std::string_view>({"main", "article"});

/* Whether `name`, lower-cased, is one of the element names in `set`. */
template <std::size_t N>
bool one_of(const std::array<std::string_view, N>& set, const std::string& name) {
    return std::ranges::contains(set, std::string_view{name});
}

Element element_of(const std::string& name) {
    if (name == "head") return Element::head;
    if (name == "title") return Element::title;
    if (name == "link") return Element::link;
    if (one_of(kRawtext, name)) return Element::rawtext;
    if (one_of(kBoilerplate, name)) return Element::boilerplate;
    if (one_of(kMain, name)) return Element::main;
    if (one_of(kCells, name)) return Element::cell;
    if (one_of(kBlocks, name)) return Element::block;
    return Element::inline_;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

/* The code point a numeric entity names — decimal, or hexadecimal after a leading `x` — or U+FFFD for one that is no
   character: not a number, past the range, a surrogate, or zero. */
std::uint32_t numeric_entity(std::string_view digits) {
    std::uint32_t cp = 0;
    std::from_chars_result parsed{};
    if (digits.starts_with('x') || digits.starts_with('X')) {
        parsed = std::from_chars(digits.data() + 1, digits.data() + digits.size(), cp, 16);
    } else {
        parsed = std::from_chars(digits.data(), digits.data() + digits.size(), cp, 10);
    }
    const bool whole = parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size();
    if (!whole || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) || cp == 0) return 0xFFFD;
    return cp;
}

/* The named entity `name` names, or nullopt: the table is the one both scans decode from. */
constexpr std::string_view kNoEntity{};
std::string_view named_entity(std::string_view name) {
    for (const auto& entry : kEntities) {
        if (entry.first == name) return entry.second;
    }
    return kNoEntity;
}

std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

/* The number of continuation bytes a UTF-8 lead byte asks for; 0 when it is no lead byte. */
std::size_t sequence_length(unsigned char lead) {
    if (lead >= 0xC2 && lead <= 0xDF) return 1;
    if (lead >= 0xE0 && lead <= 0xEF) return 2;
    if (lead >= 0xF0 && lead <= 0xF4) return 3;
    return 0;
}

/* Everything one scan keeps. */
struct Scan {
    std::string text;
    std::string main_text;
    std::string title_raw;
    std::string canonical;
    /* The boilerplate element being skipped, by depth: `<nav>` inside a skipped `<nav>` is one more level. */
    std::string skip_name;
    int skip_depth = 0;
    bool head = false;
    int main_depth = 0;
    std::size_t replaced = 0;

    /* The buffers a text node reaches now: the whole page's, and the content region's while inside one. */
    template <typename F>
    void buffers(F f) {
        f(text);
        if (main_depth > 0) f(main_text);
    }

    /* One decoded fragment: runs of whitespace collapse to one space, and none leads a line. */
    void emit(const std::string& decoded) {
        buffers([&decoded](std::string& out) {
            bool pending = false;
            for (const char c : decoded) {
                if (is_space(c)) {
                    pending = true;
                    continue;
                }
                if (pending && !out.empty() && out.back() != ' ' && out.back() != '\n') out.push_back(' ');
                pending = false;
                out.push_back(c);
            }
            if (pending && !out.empty() && out.back() != ' ' && out.back() != '\n') out.push_back(' ');
        });
    }

    /* A block boundary: the line ends here, with no trailing space, and never two lines in a row. */
    void line() {
        buffers([](std::string& out) {
            while (!out.empty() && out.back() == ' ')
                out.pop_back();
            if (!out.empty() && out.back() != '\n') out.push_back('\n');
        });
    }

    void text_node(std::string_view node) {
        if (skip_depth > 0 || head) return;
        emit(plain_utf8(node, replaced));
    }

    void open(std::string_view tag) {
        const auto name = tag_name(tag, 1);
        const bool self_closing = tag.ends_with("/>");
        const std::string_view attrs = attributes(tag);
        if (skip_depth > 0) {
            if (name == skip_name && !self_closing) ++skip_depth;
            return;
        }
        const auto kind = element_of(name);
        if (self_closing && kind != Element::link && kind != Element::block && kind != Element::cell) return;
        /* The head ends where HTML ends it: at `<body>`, or at any element that is not head content — a page may
           leave `</head>` out. */
        const bool head_content = kind == Element::title || kind == Element::rawtext || kind == Element::link ||
                                  name == "meta" || name == "base";
        if (head && !head_content) head = false;
        switch (kind) {
        case Element::head:
            head = true;
            break;
        case Element::title:
        case Element::rawtext:
            /* The loop consumes the content up to the close tag. */
            break;
        case Element::boilerplate:
            skip_name = name;
            skip_depth = 1;
            line();
            break;
        case Element::main:
            ++main_depth;
            line();
            break;
        case Element::block:
            line();
            break;
        case Element::cell:
            emit(" ");
            break;
        case Element::link:
            if (canonical.empty() && attribute_lists(attrs, "rel", "canonical"))
                canonical = attribute_value(attrs, "href");
            break;
        case Element::inline_:
            break;
        }
    }

    void close(const std::string& name) {
        if (skip_depth > 0) {
            if (name == skip_name && --skip_depth == 0) {
                skip_name.clear();
                line();
            }
            return;
        }
        switch (element_of(name)) {
        case Element::head:
            head = false;
            break;
        case Element::main:
            if (main_depth > 0) --main_depth;
            line();
            break;
        case Element::block:
        case Element::boilerplate:
            line();
            break;
        case Element::title:
        case Element::rawtext:
        case Element::cell:
        case Element::link:
        case Element::inline_:
            break;
        }
    }

    /* The name of the raw-text element whose open tag `tag` is, whose content the loop is to consume; empty for
       every other tag. */
    [[nodiscard]] static std::string raw_after(std::string_view tag) {
        auto name = tag_name(tag, 1);
        if (tag.ends_with("/>")) return {};
        const auto kind = element_of(name);
        if (kind == Element::rawtext || kind == Element::title) return name;
        return {};
    }
};

Scan run_scan(std::string_view body) {
    Scan scan;
    constexpr auto npos = std::string_view::npos;
    for (std::size_t i = 0; i < body.size();) {
        if (body.at(i) != '<') {
            auto end = body.find('<', i);
            if (end == npos) end = body.size();
            scan.text_node(body.substr(i, end - i));
            i = end;
            continue;
        }
        /* A comment, a doctype, a CDATA section or a processing instruction: to its end, kept as nothing. */
        const auto next = i + 1 < body.size() ? body.at(i + 1) : '\0';
        if (starts_with_at(body, i, "<!--")) {
            const auto end = body.find("-->", i + 4);
            i = end == npos ? body.size() : end + 3;
        } else if (next == '!' || next == '?') {
            const auto end = body.find('>', i);
            i = end == npos ? body.size() : end + 1;
        } else if (next == '/') {
            const auto end = tag_end(body, i);
            scan.close(tag_name(body, i + 2));
            i = end == npos ? body.size() : end + 1;
        } else if (std::isalpha(static_cast<unsigned char>(next)) != 0) {
            const auto end = tag_end(body, i);
            if (end == npos) break; /* an unterminated tag: the rest of the body is no text */
            const std::string_view tag = body.substr(i, end - i + 1);
            scan.open(tag);
            i = end + 1;
            if (auto raw = Scan::raw_after(tag); !raw.empty()) {
                const auto close = raw_end(body, i, raw);
                const auto content_end = close == npos ? body.size() : close;
                if (raw == "title") scan.title_raw.assign(body.substr(i, content_end - i));
                const auto close_end = close == npos ? npos : tag_end(body, close);
                i = close_end == npos ? body.size() : close_end + 1;
            }
        } else {
            scan.text_node(body.substr(i, 1)); /* a `<` that opens no tag is text */
            ++i;
        }
    }
    return scan;
}

} // namespace

std::string plain_utf8(std::string_view bytes, std::size_t& replaced) {
    std::string out;
    out.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size();) {
        const auto lead = static_cast<unsigned char>(bytes.at(i));
        if (lead == '&') {
            const auto semi = bytes.find(';', i + 1);
            const auto name = semi == std::string_view::npos || semi - i > 12 ? std::string_view{}
                                                                              : bytes.substr(i + 1, semi - i - 1);
            if (!name.empty()) {
                if (name.front() == '#') {
                    append_utf8(out, numeric_entity(name.substr(1)));
                    i = semi + 1;
                    continue;
                }
                const auto entity = named_entity(lowered(name));
                if (!entity.empty()) {
                    out.append(entity);
                    i = semi + 1;
                    continue;
                }
            }
            out.push_back('&');
            ++i;
            continue;
        }
        if (lead < 0x80) {
            out.push_back(bytes.at(i));
            ++i;
            continue;
        }
        /* One sequence: a lead byte in range and the continuation bytes it asks for. Anything else is a byte of
           another encoding, and becomes U+FFFD — one per bad byte, so a page in a single-byte encoding is counted
           as mostly replaced. */
        const auto need = sequence_length(lead);
        bool valid = need > 0 && i + need < bytes.size();
        for (std::size_t k = 1; valid && k <= need; ++k) {
            valid = (static_cast<unsigned char>(bytes.at(i + k)) & 0xC0) == 0x80;
        }
        if (valid) {
            out.append(bytes.substr(i, need + 1));
            i += need + 1;
        } else {
            out.append("\xEF\xBF\xBD");
            ++replaced;
            ++i;
        }
    }
    return out;
}

std::string plain_utf8(std::string_view bytes) {
    std::size_t replaced = 0;
    return plain_utf8(bytes, replaced);
}

std::string cut_code_points(std::string_view text, std::size_t max_chars) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text.at(i)) & 0xC0) != 0x80 && count++ == max_chars)
            return std::string{text.substr(0, i)};
    }
    return std::string{text};
}

std::string html_to_text(std::string_view fragment) {
    auto scan = run_scan(fragment);
    std::string one;
    for (const char c : scan.text) {
        if (markup::is_space(c)) {
            if (!one.empty() && one.back() != ' ') one.push_back(' ');
        } else {
            one.push_back(c);
        }
    }
    if (!one.empty() && one.back() == ' ') one.pop_back();
    return one;
}

std::expected<PageText, std::string> extract_html(std::string_view body) {
    auto scan = run_scan(body);
    if (scan.text.empty()) return std::unexpected("the page holds no text");
    const auto points = code_points(scan.text);
    if (scan.replaced > kMinReplaced && scan.replaced * 100 > points * kMaxReplacedPercent) {
        return std::unexpected("the page is not UTF-8 text");
    }
    /* The content region when it is one, else the whole body's text. */
    std::string text = code_points(scan.main_text) >= kMinMainChars ? std::move(scan.main_text) : std::move(scan.text);
    while (!text.empty() && markup::is_space(text.back()))
        text.pop_back();
    const auto kept = code_points(text);
    if (kept == 0) return std::unexpected("the page holds no text");
    if (kept > core::web::kMaxWebContentChars) {
        return std::unexpected(fmt::format("the text is over the {}-character cap", core::web::kMaxWebContentChars));
    }
    PageText page;
    page.title = cut_code_points(html_to_text(scan.title_raw), kMaxTitleChars);
    page.canonical = std::move(scan.canonical);
    page.text = std::move(text);
    return page;
}

} // namespace aw::smlq_sfw::infra::web
