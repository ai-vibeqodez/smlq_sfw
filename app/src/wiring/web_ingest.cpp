/** @file web_ingest.cpp the poll loop: one wake-up, every configured feed fetched once, each new document stored and
    published, a repeat counted and a store refusal survived until the next interval */

#include "wiring/web_ingest.hpp"

#include "core/events/web.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <cstddef>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {

WebIngest::WebIngest(std::shared_ptr<core::web::IWebContentSource> source, std::shared_ptr<core::IMemoryStore> store,
                     std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry,
                     std::vector<std::string> feeds, std::chrono::minutes dedup, web_clock_fn now, web_sleep_fn sleep,
                     std::function<core::TraceId()> trace_id)
    : source_(std::move(source)),
      store_(std::move(store)),
      bus_(std::move(bus)),
      telemetry_(std::move(telemetry)),
      feeds_(std::move(feeds)),
      dedup_(dedup),
      now_(std::move(now)),
      sleep_(std::move(sleep)),
      trace_id_(std::move(trace_id)) {}

/* ponytail: a fetch in flight outlives the cancellation — a CancellationToken on IWebContentSource::fetch. */
aw::tpl::threading::tasks::Task<void> WebIngest::run(aw::tpl::threading::CancellationToken cancel) {
    while (true) {
        try {
            co_await sleep_(kWebPollInterval, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            co_return;
        }
        /* A fetch in flight is not cut by the cancellation: `fetch` takes no token and ends under its own deadline, and
           the loop skips the feeds after it. */
        co_await poll(trace_id_(), std::chrono::floor<std::chrono::milliseconds>(now_()), cancel);
        if (cancel.is_cancellation_requested()) co_return;
    }
}

aw::tpl::threading::tasks::Task<void> WebIngest::poll(core::TraceId trace, core::Timestamp woke,
                                                      aw::tpl::threading::CancellationToken cancel) {
    const auto cutoff = woke - dedup_;
    std::size_t stored = 0;
    std::size_t duplicates = 0;
    std::size_t failures = 0;
    for (const auto& feed : feeds_) {
        if (cancel.is_cancellation_requested()) break;
        /* A feed the source could not answer — down, over a cap, off the address rule — is already its one Warn and
           its one `web_fetch_total`: the next interval is the retry, nothing here is. */
        auto documents = co_await source_->fetch(feed, trace);
        if (!documents) continue;
        for (const auto& document : *documents) {
            auto kept = co_await store_->save_web_document(trace, document, cutoff);
            if (!kept) {
                /* The store logged its Error; this is the poll's own word on it. The address, the title and the text
                   are never in the line. */
                tel::Warn("web: WEB_DOCUMENT_UNSTORED trace_id={} code={} — the poll goes on", trace,
                          kept.error().code_name());
                telemetry_->web_item(core::WebItemStatus::error);
                ++failures;
                continue;
            }
            if (!*kept) {
                telemetry_->web_item(core::WebItemStatus::duplicate);
                ++duplicates;
                continue;
            }
            telemetry_->web_item(core::WebItemStatus::stored);
            ++stored;
            bus_->publish(core::events::WebContentEvent{trace, document});
        }
    }
    tel::Debug("web: poll trace_id={} feeds={} stored={} duplicate={} error={}", trace, feeds_.size(), stored,
               duplicates, failures);
}

} // namespace aw::smlq_sfw::app::wiring
