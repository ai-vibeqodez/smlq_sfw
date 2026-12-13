/** @file html_text.hpp The page's text out of its HTML — the title, the canonical link and plain text with scripts, styles,
    comments, navigation and forms stripped, entities decoded, one line per block — bounded, and refused whole or kept */

#ifndef INFRA_WEB_SRC_HTML_TEXT_HPP
#define INFRA_WEB_SRC_HTML_TEXT_HPP

/* Private to the web source. A page is untrusted bytes from a third party: this is the one conversion both a page and
   a feed item's HTML go through, and its answer is a document or a refusal — never a throw, never a half page. It is
   a tag-level scan and not a DOM: the body is capped before it arrives (web.max_body_bytes), the scan is linear in it,
   and what it keeps is plain text a prompt can quote as data. */

#include "core/web/iweb_content_source.hpp"

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::web {

/* A title is a label, cut rather than refused: a `<title>` of a thousand characters is a keyword list, and the
   first 300 code points name the page as well as any. */
inline constexpr std::size_t kMaxTitleChars = 300;

struct PageText {
    /* The `<title>`, plain and collapsed; cut at kMaxTitleChars code points when a page's is longer. Empty when
       there is none. */
    std::string title;
    /* The href of `<link rel="canonical">` as the page wrote it, when it names one; empty otherwise. The source holds
       it to the address rule before it becomes a document's canonical address. */
    std::string canonical;
    /* Plain text, one line per block, at most kMaxWebContentChars code points. */
    std::string text;
};

/* The one conversion. The reason names what was refused and never carries the page: a text past
   kMaxWebContentChars, a body that is not UTF-8 text, or a page with nothing to keep. */
[[nodiscard]] std::expected<PageText, std::string> extract_html(std::string_view body);

/* The text alone of an HTML fragment — a feed item's title — through the same stripping: entities decoded, tags
   dropped, whitespace collapsed to one line. Never a refusal: a fragment is already bounded by its item. */
[[nodiscard]] std::string html_to_text(std::string_view fragment);

/* The UTF-8 sequences of `bytes` validated, entities decoded, whitespace as written; an invalid byte becomes
   U+FFFD. `replaced`, when given, counts them. */
[[nodiscard]] std::string plain_utf8(std::string_view bytes, std::size_t& replaced);
[[nodiscard]] std::string plain_utf8(std::string_view bytes);

/* The text's first `max_chars` code points: a cut at a character boundary, never inside one. */
[[nodiscard]] std::string cut_code_points(std::string_view text, std::size_t max_chars);

} // namespace aw::smlq_sfw::infra::web

#endif // INFRA_WEB_SRC_HTML_TEXT_HPP
