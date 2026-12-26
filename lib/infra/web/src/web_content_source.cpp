/** @file web_content_source.cpp The fetch on the worker thread: the address rule before any request, the GET and its
    redirects each held to the rule, the body cap by the transport, the page or the feed through the extraction, and
    one Warn and one counter per refusal or failure — nothing retried, nothing of a page in a log */

#include "web/web_content_source.hpp"

#include "feed.hpp"
#include "html_text.hpp"

#include "telemetry/logger.hpp"
#include "smlq_sfw/build_info.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::web {

namespace {

namespace web = core::web;

/* What a fetch accepts: a page, a feed, or anything a server answers with — the body decides, never the header, so
   a feed served as `text/html` is still read as the feed it is. */
constexpr std::string_view kAccept =
    "text/html, application/rss+xml, application/atom+xml, application/xml;q=0.9, */*;q=0.8";
bool is_redirect(std::int64_t status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

/* The address a redirect names, resolved against the one it came from: an absolute address as written, a
   path-absolute one (`/feed`) or a scheme-relative one (`//host/feed`) on the same origin. Anything else — a
   path relative to the current document, a bare query — is refused as a redirect this source cannot resolve. */
/* ponytail: a document-relative redirect is refused, not merged — RFC 3986's merge, if a public site ever needs it */
std::expected<web::WebUrl, std::string> resolve(const web::WebUrl& from, std::string_view location) {
    if (location.starts_with("//")) return web::WebUrl::parse(fmt::format("https:{}", location));
    if (location.starts_with('/')) return web::WebUrl::parse(fmt::format("{}{}", from.origin(), location));
    return web::WebUrl::parse(location);
}

/* A link a feed wrote, trimmed of the whitespace an editor left around it. */
std::string_view trimmed(std::string_view text) {
    while (!text.empty() && std::iscntrl(static_cast<unsigned char>(text.front())) != 0)
        text.remove_prefix(1);
    while (!text.empty() && std::iscntrl(static_cast<unsigned char>(text.back())) != 0)
        text.remove_suffix(1);
    return text;
}

} // namespace

std::string user_agent() {
    return fmt::format("smlq_sfw/{}", build::kVersion);
}

WebContentSource::WebContentSource(std::shared_ptr<http::IHttpTransport> transport, WebSourceOptions options,
                                   std::shared_ptr<core::ITelemetry> telemetry, http::steady_clock_fn clock)
    : transport_(std::move(transport)),
      options_(std::move(options)),
      telemetry_(std::move(telemetry)),
      clock_(std::move(clock)),
      worker_(1) {}

WebContentSource::~WebContentSource() = default;

tasks::Task<std::expected<std::vector<web::ContentDocument>, core::Error>>
WebContentSource::fetch(std::string url, core::TraceId trace_id) {
    co_return co_await worker_.run(
        [this, url = std::move(url), trace_id = std::move(trace_id)]() mutable { return run(url, trace_id); });
}

core::Error WebContentSource::reject(const core::TraceId& trace, std::string_view host, std::string reason,
                                     bool requested, std::chrono::steady_clock::time_point started) {
    tel::Warn("web: WEB_CONTENT_REJECTED trace_id={} host={} reason={}", trace, host, reason);
    telemetry_->web_fetch(core::WebFetchStatus::rejected);
    if (requested) telemetry_->observe_web_fetch_latency(std::chrono::duration<double>(clock_() - started));
    return core::Error{core::ErrorCode::web_content_rejected, std::move(reason), trace};
}

core::Error WebContentSource::fail(const core::TraceId& trace, std::string_view host, core::WebFetchStatus status,
                                   std::string message, bool requested, std::chrono::steady_clock::time_point started) {
    tel::Warn("web: WEB_FETCH_FAIL trace_id={} host={} code={}: {}", trace, host,
              core::Error{core::ErrorCode::web_fetch_fail, ""}.code_name(), message);
    telemetry_->web_fetch(status);
    if (requested) telemetry_->observe_web_fetch_latency(std::chrono::duration<double>(clock_() - started));
    return core::Error{core::ErrorCode::web_fetch_fail, std::move(message), trace};
}

std::expected<std::vector<web::ContentDocument>, core::Error> WebContentSource::run(const std::string& url,
                                                                                    const core::TraceId& trace) {
    const auto started = clock_();
    /* The address rule, before any request: an address that is not public HTTPS is refused whatever answers it. */
    auto address = web::WebUrl::parse(url);
    if (!address) return std::unexpected(reject(trace, "", address.error(), false, started));
    const bool is_feed = std::ranges::find(options_.feeds, address->str()) != options_.feeds.end();
    const std::string source_url = address->str();

    /* The requests: one, plus the redirects it answers with, each hop held to the same rule. The host is the one
       asked for: every Warn names it, and never a path or a query. The transport refuses a non-public address at
       connect, so a name that passes the rule and resolves into the host's own network is refused there too — on the
       address, which no parse of the name can know. */
    web::WebUrl current = std::move(*address);
    const std::string host{current.host()};
    std::string body;
    for (int hop = 0;; ++hop) {
        http::HttpRequest request{
            .url = current.str(),
            .body = {},
            .content_type = {},
            .headers = {fmt::format("User-Agent: {}", user_agent()), fmt::format("Accept: {}", kAccept)},
            .connect_timeout = options_.connect_timeout,
            .total_timeout = options_.timeout,
            .trace_id = trace,
            .max_body_bytes = options_.max_body_bytes,
            .refuse_non_public_addresses = true};
        auto answer = transport_->get(std::move(request));
        if (!answer) {
            const auto code = answer.error().code;
            if (code == core::ErrorCode::http_body_too_large) {
                return std::unexpected(reject(trace, host, "the body is over web.max_body_bytes", true, started));
            }
            /* The transport's own refusal of a non-public address, by its one fixed message: a page refused whole, as
               the rule refuses an address, never a fetch that merely failed — and a public address that was down stays
               the failure below, whatever else the transport said. */
            if (code == core::ErrorCode::http_unavailable && answer.error().message == http::kNonPublicAddress) {
                return std::unexpected(reject(trace, host, "a non-public address", true, started));
            }
            const auto status =
                code == core::ErrorCode::http_timeout ? core::WebFetchStatus::timeout : core::WebFetchStatus::error;
            return std::unexpected(fail(trace, host, status, answer.error().message, true, started));
        }
        if (answer->status >= 200 && answer->status < 300) {
            body = std::move(answer->body);
            telemetry_->web_bytes(body.size());
            break;
        }
        if (!is_redirect(answer->status) || answer->location.empty()) {
            return std::unexpected(fail(trace, host, core::WebFetchStatus::error,
                                        fmt::format("the server answered HTTP {}", answer->status), true, started));
        }
        if (hop == kMaxRedirects) {
            return std::unexpected(fail(trace, host, core::WebFetchStatus::error, "too many redirects", true, started));
        }
        /* A redirect is followed only where the address rule lets it: off HTTPS is refused before anything of the
           target is fetched, and the target's own text — a path, a query — is never in the message. */
        auto next = resolve(current, answer->location);
        if (!next) {
            return std::unexpected(reject(trace, host, "a redirect off the public HTTPS address rule", true, started));
        }
        current = std::move(*next);
    }

    const auto fetched_at = std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
    std::vector<web::ContentDocument> documents;
    if (is_feed) {
        /* A configured feed: each item is a document under its own link, the feed's address kept for provenance. An
           item with no usable link or no keepable text is dropped with one Warn; the fetch is still the documents
           the others made. */
        auto items = parse_feed(body);
        if (!items) return std::unexpected(reject(trace, host, items.error(), true, started));
        /* An empty feed is a feed with nothing new — a document count of zero, not a page refused. */
        for (auto& item : *items) {
            auto link = web::WebUrl::parse(trimmed(item.link));
            if (!link) {
                tel::Warn("web: WEB_CONTENT_REJECTED trace_id={} host={} reason={}", trace, host,
                          "an item of the feed names no public HTTPS link");
                continue;
            }
            auto page = extract_html(item.html.empty() ? item.title : item.html);
            if (!page) {
                tel::Warn("web: WEB_CONTENT_REJECTED trace_id={} host={} reason={}", trace, host, page.error());
                continue;
            }
            documents.push_back(web::ContentDocument{cut_code_points(html_to_text(item.title), kMaxTitleChars),
                                                     source_url, link->str(), std::move(page->text), fetched_at});
        }
        if (documents.empty() && !items->empty()) {
            return std::unexpected(reject(trace, host, "the feed holds no item that is a document", true, started));
        }
    } else {
        /* A page: one document under its canonical address when it names an HTTPS one, else under the address the
           redirects ended at. */
        auto page = extract_html(body);
        if (!page) return std::unexpected(reject(trace, host, page.error(), true, started));
        std::optional<web::WebUrl> canonical;
        if (!page->canonical.empty()) {
            if (auto parsed = web::WebUrl::parse(page->canonical); parsed) canonical = std::move(*parsed);
        }
        documents.push_back(web::ContentDocument{std::move(page->title), source_url,
                                                 canonical ? canonical->str() : current.str(), std::move(page->text),
                                                 fetched_at});
    }
    telemetry_->web_fetch(core::WebFetchStatus::ok);
    telemetry_->observe_web_fetch_latency(std::chrono::duration<double>(clock_() - started));
    tel::Debug("web: fetched trace_id={} host={} documents={} bytes={}", trace, host, documents.size(), body.size());
    return documents;
}

} // namespace aw::smlq_sfw::infra::web
