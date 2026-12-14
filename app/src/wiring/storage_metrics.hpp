/** @file storage_metrics.hpp StorageMetricsJob — the conversation database's bytes and the last backup's age, sampled
    on the run's one clock for /metrics */

#ifndef APP_SRC_WIRING_STORAGE_METRICS_HPP
#define APP_SRC_WIRING_STORAGE_METRICS_HPP

#include "core/telemetry/itelemetry.hpp"

#include "wiring/schedule.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>

namespace aw::smlq_sfw::app::wiring {

/* Samples two facts the process's own state does not carry: the SQLite file plus its WAL, and the newest verified
   backup in `backups/` beside it. Nothing here opens the database or parses a file: it stats the two paths and reads
   the backup names the rotation wrote. The loop is cancelled and joined like the retirement and backup jobs. */
class StorageMetricsJob {
public:
    StorageMetricsJob(std::filesystem::path db_path, std::shared_ptr<core::ITelemetry> telemetry, sleep_fn sleep,
                      std::chrono::milliseconds interval = std::chrono::minutes{1});

    /* Runs until `cancel` fires: reports once, then every `interval`. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> run(aw::tpl::threading::CancellationToken cancel);

private:
    void report();

    std::filesystem::path db_path_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    sleep_fn sleep_;
    std::chrono::milliseconds interval_;
};

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_STORAGE_METRICS_HPP
