/** @file html_text_test.cpp The page scan: what is stripped, what is decoded, what the content region is, and the two
    refusals at the extraction boundary — a text past the cap and a body that is not UTF-8 */

#include "html_text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::web {

namespace {

/* A page with everything the scan has an opinion about: a head with a canonical link, a script and a style; the
   chrome around the content; comments; a table; a form; entities, named and numeric; and a script spelled as text
   in the content. */
constexpr std::string_view kPage = R"(<!DOCTYPE html>
<html lang="ru"><head><meta charset="utf-8">
<title>Заголовок &amp;amp; ещё — <b>жирный</b></title>
<link rel="stylesheet" href="/style.css">
<link rel="canonical" href="https://example.com/canonical?a=1&amp;b=2">
<style>body{color:red}</style>
<script>var x = 1 < 2; document.write("<p>not text</p>");</script></head>
<body>
<nav><a href="/">Home</a> <a href="/about">About</a></nav>
<header><h1>Site name</h1></header>
<main>
<h1>The real heading</h1>
<p>First &nbsp;paragraph with <a href="/x">a link</a> and &laquo;quotes&raquo; &#1040;&#x0411; text.</p>
<!-- a comment with <p>tags</p> in it -->
<ul><li>one</li><li>two</li></ul>
<pre>  pre   formatted  </pre>
<table><tr><td>a</td><td>b</td></tr><tr><td>c</td><td>d</td></tr></table>
<form action="/search"><input name="q" value="not text"><button>Search</button></form>
<svg><circle r="1"/><text>not text</text></svg>
<p>Last &lt;script&gt;alert(1)&lt;/script&gt; line</p>
</main>
<footer>© 2026 Site</footer>
<aside>Related: something</aside>
<iframe src="/ad">not text</iframe>
</body></html>)";

constexpr std::string_view kExpected = "The real heading\n"
                                       "First paragraph with a link and «quotes» АБ text.\n"
                                       "one\n"
                                       "two\n"
                                       "pre formatted\n"
                                       "a b\n"
                                       "c d\n"
                                       "Last <script>alert(1)</script> line";

/* `count` copies of `piece`: a text of `count` code points whatever a character weighs. */
std::string repeated(std::size_t count, std::string_view piece) {
    std::string text;
    text.reserve(count * piece.size());
    for (std::size_t i = 0; i < count; ++i)
        text.append(piece);
    return text;
}

/* Forty sentences: more than the kMinMainChars a content region needs to count as the page. */
std::string filler() {
    std::string text;
    for (int i = 0; i < 40; ++i)
        text += "Sidebar filler sentence number twelve. ";
    return text;
}

} // namespace

/* Pins docs/EVENT_FLOW.md § A web document: "scripts and boilerplate are stripped before a document becomes an event",
   the title and the canonical link are read out of the head, entities are decoded, a block is a line, and a tag
   spelled as text stays text. */
TEST_CASE("web: a page's text has its scripts, styles, comments, navigation and forms stripped, and its head read",
          "[web][e2e][E2E-WEB-03]") {
    const auto page = extract_html(kPage);
    REQUIRE(page);
    CHECK(page->title == "Заголовок &amp; ещё — жирный");
    CHECK(page->canonical == "https://example.com/canonical?a=1&b=2");
    CHECK(page->text == kExpected);
    /* Nothing of what was dropped is anywhere in the document. */
    for (const auto* gone : {"not text", "Home", "About", "Site name", "© 2026", "Related", "Search", "document.write",
                             "color:red", "<p>", "<a ", "&nbsp;", "&laquo;"}) {
        INFO(gone);
        CHECK(!page->text.contains(gone));
    }

    /* The content region, when it holds a page's worth of text, is the document: the sidebar outside it is not,
       and the block's trailing space is trimmed. */
    const auto sentences = filler();
    const auto region =
        extract_html("<body><div class=\"side\">" + sentences + "</div><main><p>" + sentences + "</p></main></body>");
    REQUIRE(region);
    CHECK(region->text == sentences.substr(0, sentences.size() - 1));
    /* A region too short to be the page — a shell with the content outside it — leaves the whole body's text. */
    const auto shell = extract_html("<body><div>" + sentences + "</div><main><p>short</p></main></body>");
    REQUIRE(shell);
    CHECK(shell->text == sentences.substr(0, sentences.size() - 1) + "\nshort");

    /* A head left open — HTML allows a page to omit `</head>` — ends at the body, and the body's text is kept. */
    const auto open_head = extract_html("<html><head><title>T</title><body><p>Body text</p></body></html>");
    REQUIRE(open_head);
    CHECK(open_head->title == "T");
    CHECK(open_head->text == "Body text");

    /* No canonical link, or one that is not the page's: empty, and the source falls back to the final address. */
    const auto none = extract_html(R"(<p>x</p><link rel="alternate" href="https://example.com/a">)");
    REQUIRE(none);
    CHECK(none->canonical.empty());

    /* A fragment's text on one line: a feed item's title through the same stripping. */
    CHECK(html_to_text("  Foo <b>bar</b>\n&nbsp;baz  ") == "Foo bar baz");
    CHECK(html_to_text("") == "");
    CHECK(cut_code_points("abяcd", 3) == "abя");
}

/* Pins the contract's cap (core/web/iweb_content_source.hpp): at most kMaxWebContentChars code points of text, and a
   document over it refused whole, never cut (todo/mvp_web.md § Success criteria). */
TEST_CASE("web: a text over the cap is refused whole, and the cap counts code points", "[web][e2e][E2E-WEB-05]") {
    REQUIRE(core::web::kMaxWebContentChars == 12'000);
    const auto at_cap = extract_html("<p>" + repeated(core::web::kMaxWebContentChars, "a") + "</p>");
    REQUIRE(at_cap);
    CHECK(at_cap->text.size() == core::web::kMaxWebContentChars);
    const auto over = extract_html("<p>" + repeated(core::web::kMaxWebContentChars + 1, "a") + "</p>");
    REQUIRE(!over);
    CHECK(over.error() == "the text is over the 12000-character cap");
    /* Two bytes per character, still 12,000 characters: the cap is on what is kept, not on what it weighs. */
    const auto wide = extract_html("<p>" + repeated(core::web::kMaxWebContentChars, "\xD1\x8F") + "</p>");
    REQUIRE(wide);
    CHECK(wide->text.size() == 2 * core::web::kMaxWebContentChars);
}

/* Pins docs/EVENT_FLOW.md § A web document: this build reads UTF-8 pages; a page in another encoding is refused with
   one Warn rather than stored as replacement characters, and a stray byte in an otherwise valid page is one U+FFFD. */
TEST_CASE("web: a body in another encoding is refused, a stray byte becomes U+FFFD", "[web]") {
    /* "привет, как дела" in windows-1251: sixteen bytes, none of them a UTF-8 lead followed by what it asks for. */
    const auto foreign = extract_html("<p>\xCF\xF0\xE8\xE2\xE5\xF2, \xEA\xE0\xEA \xE4\xE5\xEB\xE0</p>");
    REQUIRE(!foreign);
    CHECK(foreign.error() == "the page is not UTF-8 text");
    const auto stray = extract_html("<p>One \x92 stray quote in an otherwise fine page of text.</p>");
    REQUIRE(stray);
    CHECK(stray->text == "One \xEF\xBF\xBD stray quote in an otherwise fine page of text.");
}

/* A page with nothing to keep is refused rather than stored empty — a shell of a page is no document. */
TEST_CASE("web: a page with no text is refused", "[web]") {
    const auto shell = extract_html("<html><head><title>Only a title</title></head><body><nav><a href=\"/\">x</a></nav>"
                                    "<script>1<2</script></body></html>");
    REQUIRE(!shell);
    CHECK(shell.error() == "the page holds no text");
    CHECK(!extract_html("<!-- a comment only -->"));
    CHECK(!extract_html(""));
}

} // namespace aw::smlq_sfw::infra::web
