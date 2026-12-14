/** @file storage_metrics.cpp The sampler behind storage_size_bytes and backup_last_success_timestamp_seconds */

#include "wiring/storage_metrics.hpp"

#include "wiring/backup.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <chrono>
#include <cstdint>
#include <system_error>
#include <utility>

namespace aw::smlq_sfw::app::wiring {

StorageMetricsJob::StorageMetricsJob(std::filesystem::path db_path, std::shared_ptr<core::ITelemetry> telemetry,
                                     sleep_fn sleep, std::chrono::milliseconds interval)
    : db_path_(std::move(db_path)),
      telemetry_(std::move(telemetry)),
      sleep_(std::move(sleep)),
      interval_(interval) {}

aw::tpl::threading::tasks::Task<void> StorageMetricsJob::run(aw::tpl::threading::CancellationToken cancel) {
    while (true) {
        report();
        try {
            co_await sleep_(interval_, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            co_return;
        }
    }
}

void StorageMetricsJob::report() {
    std::error_code error;
    const auto main = std::filesystem::file_size(db_path_, error);
    if (!error) {
        /* The WAL is what a running database's growth is visible in before the next checkpoint; it may not exist yet. */
        std::error_code wal_error;
        const auto wal = std::filesystem::file_size(std::filesystem::path{db_path_}.concat("-wal"), wal_error);
        telemetry_->set_storage_bytes(main + (wal_error ? std::uintmax_t{0} : wal));
    }
    if (const auto at = latest_backup_time(db_path_); at) {
        telemetry_->set_backup_last_success(
            core::Timestamp{std::chrono::duration_cast<std::chrono::milliseconds>(at->time_since_epoch())});
    }
}

} // namespace aw::smlq_sfw::app::wiring
