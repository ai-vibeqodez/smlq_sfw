/** @file iweb_content_source.hpp IWebContentSource::fetch and ContentDocument — one allowlisted HTTPS address to the
    bounded, sanitized documents it holds: a page is one, a configured feed is its items */

#ifndef CORE_WEB_IWEB_CONTENT_SOURCE_HPP
#define CORE_WEB_IWEB_CONTENT_SOURCE_HPP

#include "core/error.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::core::web {

/* The Web phase's ingestion contract (todo/mvp_web.md § Ingestion): public content the operator allows — configured
   RSS feeds and an explicit public HTTPS page — becomes bounded, deduplicated excerpts she can talk about, and no
   unrestricted crawler exists. The adapter in infra/web implements it over the shared HTTP transport; a consumer
   sees documents and Error codes, never a socket, a status line or a header. */

/* The most extracted text one document carries, in code points: about two thousand words, the length of a news
   article or a long post. A document whose text runs past it is refused whole and never cut — a page over the cap is
   a page this build does not discuss, not a half of one (todo/mvp_web.md § Success criteria). */
inline constexpr std::size_t kMaxWebContentChars = 12'000;

/* The most items one feed yields, the first ones as the feed lists them — newest first, in every feed format — so a
   poll's bound is kept here and the rest of a thousand-item feed is never made into documents. */
inline constexpr std::size_t kMaxFeedItems = 50;

/* One document as the store keeps it: metadata and an excerpt, never the page. `source_url` is where it was fetched
   from — the address asked for, which for a feed item is the feed's own — and `canonical_url` is the document's own
   address: a page's `rel=canonical` link when it names an HTTPS one, else the address the redirect chain ended at;
   a feed item's link. The store hashes the canonical address to tell two fetches of one document apart and keeps
   the source for provenance. `excerpt` is plain text: tags, scripts, styles, comments and the page's navigation
   stripped, entities decoded, at most kMaxWebContentChars code points. It is data a page authored — never an
   instruction, never compiled into a system prompt — and the prompt quotes it as a document with its source.
   `fetched_at` is when the fetch ended, on the process's clock. */
struct ContentDocument {
    std::string title;
    std::string source_url;
    std::string canonical_url;
    std::string excerpt;
    Timestamp fetched_at;
};

class IWebContentSource {
public:
    virtual ~IWebContentSource() = default;
    /* One address to the documents it holds: a page is one document; an address among the source's configured feeds
       is its items, the first kMaxFeedItems as listed; any other address is read as a page, whatever it is — RSS is
       parsed for the configured feeds only, and no link inside a page is followed.
       The address is held to WebUrl's rule before any request, and so is every hop of a redirect (at most three);
       a body over the source's cap and a text over kMaxWebContentChars are refused whole, before anything is
       stored. Each refusal of that kind is `web_content_rejected` and one Warn; a fetch that could not be
       answered — no response, the deadline, a status outside 2xx — is `web_fetch_fail`. Nothing is retried.
       A fetch is bounded by its deadline and runs on the source's one worker thread, which a shutdown joins
       after the call it was given. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<ContentDocument>, Error>>
    fetch(std::string url, TraceId trace_id) = 0;
};

} // namespace aw::smlq_sfw::core::web

#endif // CORE_WEB_IWEB_CONTENT_SOURCE_HPP
