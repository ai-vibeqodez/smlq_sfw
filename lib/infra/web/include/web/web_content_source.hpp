/** @file web_content_source.hpp WebContentSource — the web source behind core::web::IWebContentSource: one public
    HTTPS address, held to the address rule at every hop, to the bounded documents it holds, over the shared transport */

#ifndef INFRA_WEB_WEB_CONTENT_SOURCE_HPP
#define INFRA_WEB_WEB_CONTENT_SOURCE_HPP

#include "core/telemetry/itelemetry.hpp"
#include "core/web/iweb_content_source.hpp"
#include "core/web/web_url.hpp"
#include "http/http_transport.hpp"
#include "http/http_worker.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::web {

namespace tasks = aw::tpl::threading::tasks;

/* The Web phase's ingestion source (docs/EVENT_FLOW.md § A web document): a page the model or the operator names
   and the feeds the operator configured become bounded documents — plain text, the page's chrome stripped, the
   title and the two addresses kept — or a refusal that names what was wrong and never the page. It owns the HTTP
   transport handle and the thread a fetch runs on; the composition root is the only place that names it. */

/* The most redirects one fetch follows. A chain that needs more is a fetch that failed, not a page. */
inline constexpr int kMaxRedirects = 3;

/* What the `web` section configures of one fetch (docs/CONFIGURATION.md, the web rows). The text cap is not here:
   kMaxWebContentChars is the contract's own number. */
struct WebSourceOptions {
    /* The feeds polled for documents, as the configuration writes them: the only addresses read as feeds. */
    std::vector<std::string> feeds;
    std::chrono::milliseconds connect_timeout{2000};
    /* One request's whole time, `web.fetch_timeout_sec`; a redirect chain may take it per hop. */
    std::chrono::milliseconds timeout{10000};
    /* The largest body one request holds, `web.max_body_bytes`; the transport stops reading past it. */
    std::size_t max_body_bytes = std::size_t{1} << 20U;
};

/* The `User-Agent` a public server is told: the build's name and version, so a fetch of this process is
   identifiable in an access log and never mistaken for a browser. */
[[nodiscard]] std::string user_agent();

class WebContentSource final : public core::web::IWebContentSource {
public:
    /* `transport` is used from the worker's thread only. One worker thread is the source's whole concurrency — a
       poll is sequential and a page asked for on demand can wait its turn — so nothing here needs a second. */
    WebContentSource(std::shared_ptr<http::IHttpTransport> transport, WebSourceOptions options,
                     std::shared_ptr<core::ITelemetry> telemetry, http::steady_clock_fn clock);
    ~WebContentSource() override;

    [[nodiscard]] tasks::Task<std::expected<std::vector<core::web::ContentDocument>, core::Error>>
    fetch(std::string url, core::TraceId trace_id) override;

private:
    /* The whole fetch on the worker thread: the address rule, the requests and their redirects, the extraction,
       and what is logged and counted of it. */
    [[nodiscard]] std::expected<std::vector<core::web::ContentDocument>, core::Error> run(const std::string& url,
                                                                                          const core::TraceId& trace);

    /* One document refused whole: one Warn, one `rejected` and the error to answer with — the page never in the
       message. `requested` says whether a request was made, and so whether a time is observed. */
    [[nodiscard]] core::Error reject(const core::TraceId& trace, std::string_view host, std::string reason,
                                     bool requested, std::chrono::steady_clock::time_point started);
    /* One fetch that could not be answered: one Warn, one `error` or `timeout`, and the error to answer with. */
    [[nodiscard]] core::Error fail(const core::TraceId& trace, std::string_view host, core::WebFetchStatus status,
                                   std::string message, bool requested, std::chrono::steady_clock::time_point started);

    std::shared_ptr<http::IHttpTransport> transport_;
    WebSourceOptions options_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    http::steady_clock_fn clock_;
    /* Declared last: its destructor joins the thread, so a fetch still running finishes first, bounded by the
       request's own timeout. */
    http::HttpWorker worker_;
};

} // namespace aw::smlq_sfw::infra::web

#endif // INFRA_WEB_WEB_CONTENT_SOURCE_HPP
