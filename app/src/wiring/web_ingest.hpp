/** @file web_ingest.hpp WebIngest and kWebPollInterval — the poll that reads the configured feeds into the store and
    publishes each new document */

#ifndef APP_SRC_WIRING_WEB_INGEST_HPP
#define APP_SRC_WIRING_WEB_INGEST_HPP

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
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace aw::smlq_sfw::app::wiring {

/* How often the configured feeds are read. A constant, not a setting, like the deferred tick: the plan's number, so
   the poll, the tests and the documentation cannot disagree about it, and an operator has one number fewer to set. */
inline constexpr std::chrono::minutes kWebPollInterval{15};

/* The wall clock the cutoff is read from and the sleeper, injected like retention's: production is the system clock
   and aw::tpl's async_sleep, a test a hand-set clock and a sleeper that never waits. */
using web_clock_fn = std::function<std::chrono::system_clock::time_point()>;
using web_sleep_fn = std::function<aw::tpl::threading::tasks::detail::CancelableSleepAwaiter(
    std::chrono::milliseconds, aw::tpl::threading::CancellationToken)>;

/* Reads every configured feed once per kWebPollInterval, stores each document the store does not already hold under
   the dedup window, and publishes one `WebContentEvent` per stored document. The loop is cancelled at shutdown
   (`async_sleep` throws) and holds no thread of its own. A feed the source could not answer is already one Warn and
   one counter — the source's — so nothing is retried here; a store refusal is one Warn and the poll goes on at its
   next interval, never a tight retry. The first poll is one interval after start, not at start: a restart is not a
   reason to read every feed again, and a process that fails at start never reaches the web. */
class WebIngest {
public:
    WebIngest(std::shared_ptr<core::web::IWebContentSource> source, std::shared_ptr<core::IMemoryStore> store,
              std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry,
              std::vector<std::string> feeds, std::chrono::minutes dedup, web_clock_fn now, web_sleep_fn sleep,
              std::function<core::TraceId()> trace_id);

    /* Runs until `cancel` fires. A poll in progress finishes the fetch it is in under the source's own deadline and
       skips the rest of the feed list, so a shutdown is bounded by one fetch. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> run(aw::tpl::threading::CancellationToken cancel);

private:
    /* One pass over the feeds on one trace: the cutoff is the wake-up less the window, so every document of the pass
       is judged against the same instant. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> poll(core::TraceId trace, core::Timestamp woke,
                                                             aw::tpl::threading::CancellationToken cancel);

    std::shared_ptr<core::web::IWebContentSource> source_;
    std::shared_ptr<core::IMemoryStore> store_;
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
