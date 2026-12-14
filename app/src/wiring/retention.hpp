/** @file retention.hpp RetentionJob — the nightly 03:00 local cleanup of old messages and old turn traces */

#ifndef APP_SRC_WIRING_RETENTION_HPP
#define APP_SRC_WIRING_RETENTION_HPP

#include "core/error.hpp"
#include "core/storage/memory_store.hpp"
#include "core/types.hpp"

#include "wiring/schedule.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <expected>
#include <functional>
#include <memory>

namespace aw::smlq_sfw::app::wiring {

/* The trace prune, injected the same way as the clock: production is the storage module's one DELETE, a test records
   the cutoff. */
using trace_prune_fn = std::function<std::expected<std::size_t, core::Error>(core::Timestamp)>;

/* Deletes messages older than `retention_days` and turn traces older than `trace_retention_days` once a day, at local
   03:00, on the injected clock and sleeper. The loop is cancelled at shutdown (`async_sleep` throws) and holds no
   thread of its own. A failed trace prune is one Warn: the journal's cleanup never stops the message retention. */
class RetentionJob {
public:
    RetentionJob(std::shared_ptr<core::IMemoryStore> store, int retention_days, int trace_retention_days,
                 trace_prune_fn prune_traces, system_clock_fn now, local_calendar_fn local, local_to_unix_fn to_unix,
                 sleep_fn sleep);

    /* Runs until `cancel` fires. The first cleanup is the next 03:00, not at start. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> run(aw::tpl::threading::CancellationToken cancel);

private:
    std::shared_ptr<core::IMemoryStore> store_;
    int retention_days_;
    int trace_retention_days_;
    trace_prune_fn prune_traces_;
    system_clock_fn now_;
    local_calendar_fn local_;
    local_to_unix_fn to_unix_;
    sleep_fn sleep_;
};

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_RETENTION_HPP
