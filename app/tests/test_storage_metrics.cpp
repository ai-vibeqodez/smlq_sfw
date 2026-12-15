/** @file test_storage_metrics.cpp the storage sampler's first pass: the database plus WAL's bytes, and the newest
    verified backup's instant, while a .part and older backups stay out of the answer */

#include "telemetry/metrics.hpp"
#include "wiring/storage_metrics.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include "test_env.hpp"

namespace app = aw::smlq_sfw::app::wiring;
namespace tasks = aw::tpl::threading::tasks;
namespace tel = aw::smlq_sfw::telemetry;

namespace {

/* The first report is already done when this sleeper throws, which is how shutdown cancels the sample loop. */
struct CancelAfterReport {
    tasks::detail::CancelableSleepAwaiter operator()(std::chrono::milliseconds,
                                                     aw::tpl::threading::CancellationToken) const {
        throw aw::tpl::OperationCanceledException{};
    }
};

std::chrono::system_clock::time_point at(std::int64_t seconds) {
    return std::chrono::system_clock::time_point{std::chrono::seconds{seconds}};
}

void write_file(const std::filesystem::path& path, std::string_view text) {
    std::ofstream file{path, std::ios::binary};
    REQUIRE(file.good());
    file << text;
}

/* The standard lets a file clock convert through either the system clock's epoch (`to_sys`/`from_sys`) or UTC's
   (`to_utc`/`from_utc`); libstdc++ and libc++ chose the system clock and MSVC chose UTC, so the clock is a template
   parameter and the branch this library lacks stays uninstantiated. `utc_clock` is taken from the time point's own
   clock because libc++ declares it only with its experimental tzdb enabled, which the presets do not turn on. */
template <typename Clock>
Clock::time_point as_file_time(const std::chrono::system_clock::time_point& instant) {
    if constexpr (requires { Clock::from_sys(instant); }) {
        return Clock::from_sys(instant);
    } else {
        using UtcClock = decltype(Clock::to_utc(typename Clock::time_point{}))::clock;
        return Clock::from_utc(UtcClock::from_sys(instant));
    }
}

void set_written_at(const std::filesystem::path& path, std::int64_t seconds) {
    std::error_code error;
    const auto file_time = as_file_time<std::filesystem::file_time_type::clock>(at(seconds));
    std::filesystem::last_write_time(path, file_time, error);
    REQUIRE_FALSE(error);
}

void run_one_pass(app::StorageMetricsJob& job) {
    aw::tpl::threading::CancellationTokenSource cancel;
    tasks::TaskGroup group;
    std::exception_ptr error;
    tasks::co_spawn(group, job.run(cancel.token()), [&error](std::exception_ptr ep) { error = ep; });
    group.wait();
    REQUIRE(!error);
}

} // namespace

TEST_CASE("storage metrics: database and WAL bytes, and the newest backup's time reach the gauges",
          "[app][storage][metrics]") {
    smlq_test::ScratchDatabase db{"storage-metrics"};
    const std::filesystem::path database{db.path()};
    std::error_code error;
    std::filesystem::create_directories(database.parent_path(), error);
    REQUIRE_FALSE(error);
    write_file(database, "1234");
    write_file(database.string() + "-wal", "56");

    const auto backups = database.parent_path() / "backups";
    std::filesystem::create_directories(backups, error);
    REQUIRE_FALSE(error);
    const auto older = backups / "state-2025-12-08.sqlite3";
    const auto newest = backups / "state-2025-12-09.sqlite3";
    const auto partial = backups / "state-2025-12-10.sqlite3.part";
    write_file(older, "old");
    write_file(newest, "new");
    write_file(partial, "unfinished");
    set_written_at(older, 1764900000);
    set_written_at(newest, 1765000000);
    set_written_at(partial, 1765100000);

    auto created = tel::Telemetry::create("127.0.0.1:0");
    REQUIRE(created.has_value());
    auto telemetry = std::shared_ptr<tel::Telemetry>(std::move(*created));
    app::StorageMetricsJob job{database, telemetry, CancelAfterReport{}};
    run_one_pass(job);

    const auto text = telemetry->render();
    REQUIRE(text.contains("storage_size_bytes 6\n"));
    REQUIRE(text.contains("backup_last_success_timestamp_seconds 1765000000\n"));
}
