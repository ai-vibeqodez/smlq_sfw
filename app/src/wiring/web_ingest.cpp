/** @file web_ingest.cpp the poll loop: one wake-up, every configured feed fetched once, each new document stored,
     split into chunks and embedded, published, a repeat counted and a store refusal survived until the next interval */

#include "wiring/web_ingest.hpp"

#include "core/events/web.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {

namespace {

/* The byte offset `count` code points after `from`, or the end of the text: a code point is a byte that does not
   continue a sequence, so a malformed string still answers a bound inside it. */
std::size_t advance_code_points(std::string_view text, std::size_t from, std::size_t count) {
    std::size_t points = 0;
    for (std::size_t index = from; index < text.size(); ++index) {
        if ((static_cast<unsigned char>(text.at(index)) & 0xC0) == 0x80) continue;
        if (points == count) return index;
        ++points;
    }
    return text.size();
}

} // namespace

std::vector<std::string> chunk_web_text(std::string_view text) {
    std::vector<std::string> chunks;
    std::size_t start = 0;
    while (start < text.size() && chunks.size() < kWebChunksPerDocument) {
        const std::size_t end = advance_code_points(text, start, kWebChunkChars);
        chunks.emplace_back(text.substr(start, end - start));
        if (end >= text.size()) break;
        start = advance_code_points(text, start, kWebChunkChars - kWebChunkOverlap);
    }
    return chunks;
}

WebIngest::WebIngest(std::shared_ptr<core::web::IWebContentSource> source, std::shared_ptr<core::IMemoryStore> store,
                     std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<aw::tobus::IEventBus> bus,
                     std::shared_ptr<core::ITelemetry> telemetry, std::vector<std::string> feeds,
                     std::chrono::minutes dedup, web_clock_fn now, web_sleep_fn sleep,
                     std::function<core::TraceId()> trace_id)
    : source_(std::move(source)),
      store_(std::move(store)),
      llm_(std::move(llm)),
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
        /* At most kWebDocumentsPerPoll new documents per pass, and a pass that has them reads no feed after it: the
           rest wait for the next poll, and the dedup window is what lets that poll skip the ones already taken and
           reach the ones behind them. */
        if (cancel.is_cancellation_requested() || stored >= kWebDocumentsPerPoll) break;
        /* A feed the source could not answer — down, over a cap, off the address rule — is already its one Warn and
           its one `web_fetch_total`: the next interval is the retry, nothing here is. */
        auto documents = co_await source_->fetch(feed, trace);
        if (!documents) continue;
        for (const auto& document : *documents) {
            if (stored >= kWebDocumentsPerPoll) break;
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
            co_await chunk_and_embed(trace, cancel, **kept, document.excerpt);
        }
    }
    tel::Debug("web: poll trace_id={} feeds={} stored={} duplicate={} error={}", trace, feeds_.size(), stored,
               duplicates, failures);
}

aw::tpl::threading::tasks::Task<void> WebIngest::chunk_and_embed(core::TraceId trace,
                                                                 aw::tpl::threading::CancellationToken cancel,
                                                                 std::int64_t document_id, std::string_view excerpt) {
    const auto chunks = chunk_web_text(excerpt);
    auto ids = co_await store_->save_web_chunks(trace, document_id, chunks);
    if (!ids) {
        /* The document is stored and published; only its retrieval by meaning is lost. The store logged its Error. */
        tel::Warn("web: WEB_CHUNKS_UNSTORED trace_id={} code={} — the document stays", trace, ids.error().code_name());
        co_return;
    }
    if (!llm_) co_return;
    for (std::size_t index = 0; index < ids->size() && index < chunks.size(); ++index) {
        /* Shutdown ends the loop here, with the chunk before it stored and embedded; the rest are not asked for. */
        if (cancel.is_cancellation_requested()) co_return;
        /* One attempt: an embedding is enrichment, so the chunk is left stored and the next one is a better use of
           the embedding server than a second try. The text is never in the line; the chunk is named by its place. */
        auto embedding =
            co_await llm_->embed(core::llm::EmbeddingRequest{.trace_id = trace, .input = chunks.at(index)});
        telemetry_->embedding_request(embedding ? core::EmbeddingStatus::ok
                                                : core::embedding_status(embedding.error().code));
        if (!embedding) {
            tel::Warn("web: WEB_CHUNK_UNEMBEDDED trace_id={} chunk={} code={} — the chunk stays", trace, index + 1,
                      embedding.error().code_name());
            continue;
        }
        auto saved = co_await store_->save_web_chunk_embedding(trace, ids->at(index), embedding->model,
                                                               std::move(embedding->vector));
        if (!saved) {
            tel::Warn("web: WEB_CHUNK_UNEMBEDDED trace_id={} chunk={} code={} — the chunk stays", trace, index + 1,
                      saved.error().code_name());
        }
    }
}

} // namespace aw::smlq_sfw::app::wiring
