/** @file retention.cpp The cleanup loop: at local 03:00, delete what the two retention windows no longer keep */

#include "wiring/retention.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <chrono>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {

namespace {

constexpr int kRetentionHour = 3;

} // namespace

RetentionJob::RetentionJob(std::shared_ptr<core::IMemoryStore> store, int retention_days, int trace_retention_days,
                           trace_prune_fn prune_traces, system_clock_fn now, local_calendar_fn local,
                           local_to_unix_fn to_unix, sleep_fn sleep)
    : store_(std::move(store)),
      retention_days_(retention_days),
      trace_retention_days_(trace_retention_days),
      prune_traces_(std::move(prune_traces)),
      now_(std::move(now)),
      local_(std::move(local)),
      to_unix_(std::move(to_unix)),
      sleep_(std::move(sleep)) {}

aw::tpl::threading::tasks::Task<void> RetentionJob::run(aw::tpl::threading::CancellationToken cancel) {
    while (true) {
        const auto now = now_();
        const auto run_at = next_daily_run(now, kRetentionHour, local_, to_unix_);
        const auto wait = std::chrono::ceil<std::chrono::milliseconds>(run_at - now);
        try {
            co_await sleep_(wait, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            co_return;
        }
        const auto woke = now_();
        const auto cutoff = std::chrono::floor<std::chrono::milliseconds>(woke - std::chrono::days{retention_days_});
        auto removed = co_await store_->remove_older_than(core::TraceId{}, cutoff);
        if (removed) {
            tel::Info("memory: retention removed={} older than {} days", *removed, retention_days_);
        }
        if (prune_traces_) {
            const auto trace_cutoff =
                std::chrono::floor<std::chrono::milliseconds>(woke - std::chrono::days{trace_retention_days_});
            auto traces = prune_traces_(trace_cutoff);
            if (traces) {
                tel::Info("trace: retention removed={} older than {} days", *traces, trace_retention_days_);
            } else {
                tel::Warn("trace: retention failed code={} — the journal keeps growing until the next run",
                          traces.error().code_name());
            }
        }
    }
}

} // namespace aw::smlq_sfw::app::wiring
