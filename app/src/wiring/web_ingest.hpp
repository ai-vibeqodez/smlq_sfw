/** @file web_ingest.hpp WebIngest, kWebPollInterval and the poll's chunking bounds — the poll that reads the configured
    feeds into the store, splits each new document into chunks, embeds them and publishes the document */

#ifndef APP_SRC_WIRING_WEB_INGEST_HPP
#define APP_SRC_WIRING_WEB_INGEST_HPP

#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/trace_id.hpp"
#include "core/types.hpp"
#include "core/web/iweb_content_source.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/detail/cancelable_sleep_awaiter.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/event_bus.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::app::wiring {

/* How often the configured feeds are read. A constant, not a setting, like the deferred tick: the plan's number, so
   the poll, the tests and the documentation cannot disagree about it, and an operator has one number fewer to set. */
inline constexpr std::chrono::minutes kWebPollInterval{15};

/* The poll's ingestion bounds, constants for the same reason: a document is split into pieces of kWebChunkChars code
   points that overlap by kWebChunkOverlap, at most kWebChunksPerDocument of them, and one pass stores at most
   kWebDocumentsPerPoll new documents — each one a handful of embedding calls — so a feed with a thousand new items
   is ingested over successive passes rather than in one. */
inline constexpr std::size_t kWebChunkChars = 800;
inline constexpr std::size_t kWebChunkOverlap = 120;
inline constexpr std::size_t kWebChunksPerDocument = 16;
inline constexpr std::size_t kWebDocumentsPerPoll = 5;

/* The document's text in overlapping pieces: kWebChunkChars code points each, the next starting kWebChunkOverlap
   code points before the last one ended, at most kWebChunksPerDocument of them and the rest of a longer text left
   out. Code points, as the document cap counts them, so a Cyrillic letter is one piece's worth and no piece ends
   inside a character. Empty text is no chunk. */
[[nodiscard]] std::vector<std::string> chunk_web_text(std::string_view text);

/* The wall clock the cutoff is read from and the sleeper, injected like retention's: production is the system clock
   and aw::tpl's async_sleep, a test a hand-set clock and a sleeper that never waits. */
using web_clock_fn = std::function<std::chrono::system_clock::time_point()>;
using web_sleep_fn = std::function<aw::tpl::threading::tasks::detail::CancelableSleepAwaiter(
    std::chrono::milliseconds, aw::tpl::threading::CancellationToken)>;

/* Reads every configured feed once per kWebPollInterval, stores at most kWebDocumentsPerPoll documents the store does
   not already hold under the dedup window, splits each into chunks, embeds every chunk through the injected client —
   one attempt, so a failed embedding is one Warn and the chunk stays, never retrieved — and publishes one
   `WebContentEvent` per stored document. A client that is absent stores the chunks and embeds nothing, which is what
   a rig that is not about embeddings gets. The loop is cancelled at shutdown (`async_sleep` throws) and holds no
   thread of its own. A feed the source could not answer is already one Warn and one counter — the source's — so
   nothing is retried here; a store refusal is one Warn and the poll goes on at its next interval, never a tight
   retry. The first poll is one interval after start, not at start: a restart is not a reason to read every feed
   again, and a process that fails at start never reaches the web. */
class WebIngest {
public:
    WebIngest(std::shared_ptr<core::web::IWebContentSource> source, std::shared_ptr<core::IMemoryStore> store,
              std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<aw::tobus::IEventBus> bus,
              std::shared_ptr<core::ITelemetry> telemetry, std::vector<std::string> feeds, std::chrono::minutes dedup,
              web_clock_fn now, web_sleep_fn sleep, std::function<core::TraceId()> trace_id);

    /* Runs until `cancel` fires. A poll in progress finishes the fetch it is in under the source's own deadline and
       the chunk it is embedding under the client's, and skips the rest of the feed list, so a shutdown is bounded by
       one fetch and one embedding. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> run(aw::tpl::threading::CancellationToken cancel);

private:
    /* One pass over the feeds on one trace: the cutoff is the wake-up less the window, so every document of the pass
       is judged against the same instant. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> poll(core::TraceId trace, core::Timestamp woke,
                                                             aw::tpl::threading::CancellationToken cancel);

    /* A stored document's chunks: split, stored under its row in one call, and each embedded once — the chunk is
       stored before any embedding, so a failed or missing embedding costs only its retrieval, never the chunk. A
       cancellation ends it between two chunks; the ones not yet embedded are left stored and unembedded, which costs
       their retrieval alone. The address, the title and the text are never in a line. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> chunk_and_embed(core::TraceId trace,
                                                                        aw::tpl::threading::CancellationToken cancel,
                                                                        std::int64_t document_id,
                                                                        std::string_view excerpt);

    std::shared_ptr<core::web::IWebContentSource> source_;
    std::shared_ptr<core::IMemoryStore> store_;
    std::shared_ptr<core::llm::ILLMClient> llm_;
    std::shared_ptr<aw::tobus::IEventBus> bus_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::vector<std::string> feeds_;
    std::chrono::minutes dedup_;
    web_clock_fn now_;
    web_sleep_fn sleep_;
    std::function<core::TraceId()> trace_id_;
};

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_WEB_INGEST_HPP
