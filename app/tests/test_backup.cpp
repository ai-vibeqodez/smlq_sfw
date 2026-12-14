/** @file test_backup.cpp the nightly backup on a fixed clock: the copy, the rotation counts, a failed copy, the skip at
    the ceiling, and the restore drill — copy a backup aside, open it through the store and read the conversation back */

#include "core/storage/memory_store.hpp"
#include "core/trace_id.hpp"
#include "storage/backup.hpp"
#include "storage/memory_store_factory.hpp"
#include "wiring/backup.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "log_capture.hpp"
#include "test_env.hpp"

namespace core = aw::smlq_sfw::core;
namespace app = aw::smlq_sfw::app::wiring;
namespace storage = aw::smlq_sfw::infra::storage;
namespace tasks = aw::tpl::threading::tasks;
namespace plat = aw::smlq_sfw::platform;

namespace {

/* A fixed calendar: the fields are UTC, so the names and instants a case spells are the ones a reader can check. */
std::optional<plat::LocalCalendar> utc_calendar(std::int64_t unix_seconds) {
    const auto instant = std::chrono::sys_seconds{std::chrono::seconds{unix_seconds}};
    const auto day = std::chrono::floor<std::chrono::days>(instant);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss parts{instant - day};
    return plat::LocalCalendar{static_cast<int>(date.year()),
                               static_cast<int>(static_cast<unsigned>(date.month())),
                               static_cast<int>(static_cast<unsigned>(date.day())),
                               static_cast<int>(parts.hours().count()),
                               static_cast<int>(parts.minutes().count()),
                               static_cast<int>(parts.seconds().count())};
}

std::optional<std::int64_t> utc_to_unix(const plat::LocalCalendar& local) {
    if (local.month < 1 || local.month > 12) return std::nullopt;
    const std::chrono::year_month_day first{
        std::chrono::year{local.year}, std::chrono::month{static_cast<unsigned>(local.month)}, std::chrono::day{1}};
    const auto instant = std::chrono::sys_days{first} + std::chrono::days{local.day - 1} +
                         std::chrono::hours{local.hour} + std::chrono::minutes{local.minute} +
                         std::chrono::seconds{local.second};
    return std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch()).count();
}

/* 2025-12-09T02:00:00Z, the hour the backup runs at, and the date its file is named after. */
constexpr std::int64_t kTwoAm = 1765245600;
constexpr std::string_view kToday = "state-2025-12-09.sqlite3";

std::chrono::system_clock::time_point clock_at(std::int64_t unix_seconds) {
    return std::chrono::system_clock::time_point{std::chrono::seconds{unix_seconds}};
}

/* The clock stands still: the schedule's next 02:00 is the next day, whatever the pass below is doing. */
std::chrono::system_clock::time_point two_am() {
    return clock_at(kTwoAm);
}

/* The first wait is already over (no suspension); the second throws, which is how shutdown cancels a sleeper. */
struct CancelOnSecondSleep {
    tasks::detail::CancelableSleepAwaiter operator()(std::chrono::milliseconds,
                                                     aw::tpl::threading::CancellationToken token) const {
        if (++calls > 1) throw aw::tpl::OperationCanceledException{};
        return {std::chrono::milliseconds{0}, token};
    }
    mutable int calls = 0;
};

core::MemoryMessage stored_message() {
    core::MemoryMessage message;
    message.chat_id = 1000;
    message.message_id = 2001;
    message.sender_user_id = 1000;
    message.text = "привет";
    message.created_at = core::Timestamp{std::chrono::seconds{1765000000}};
    return message;
}

/* The production copy the graph injects, over the case's own database file. */
app::backup_copy_fn disk_copy(std::string path) {
    return [path = std::move(path)](const std::filesystem::path& destination) {
        return storage::backup_database(path, destination.string());
    };
}

/* Runs one pass of the job and waits for it: the sleeper lets the first wake-up through and throws on the next. */
void run_one_pass(app::BackupJob& job) {
    aw::tpl::threading::CancellationTokenSource cancel;
    tasks::TaskGroup group;
    std::exception_ptr error;
    tasks::co_spawn(group, job.run(cancel.token()), [&error](std::exception_ptr ep) { error = ep; });
    group.wait();
    REQUIRE(!error);
}

std::filesystem::path backup_directory(const smlq_test::ScratchDatabase& db) {
    return std::filesystem::path{db.path()}.parent_path() / "backups";
}

/* One dated file per day, oldest last, in the job's own naming: the rotation reads names, never contents. */
void seed_backups(const std::filesystem::path& directory, int count) {
    const std::chrono::year_month_day newest{std::chrono::year{2025}, std::chrono::month{12}, std::chrono::day{8}};
    for (int index = 0; index < count; ++index) {
        const std::chrono::year_month_day spelled{std::chrono::sys_days{newest} - std::chrono::days{index}};
        const auto name = fmt::format("state-{:04d}-{:02d}-{:02d}.sqlite3", static_cast<int>(spelled.year()),
                                      static_cast<int>(static_cast<unsigned>(spelled.month())),
                                      static_cast<int>(static_cast<unsigned>(spelled.day())));
        std::ofstream file{directory / name, std::ios::binary};
        REQUIRE(file.good());
        file << "seed";
    }
}

std::set<std::string> names_in(const std::filesystem::path& directory) {
    std::set<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator{directory}) {
        names.insert(entry.path().filename().string());
    }
    return names;
}

} // namespace

TEST_CASE("E2E-BACKUP-01 the nightly backup writes one verified copy and rotates a fresh directory to nothing",
          "[app][backup][E2E-BACKUP-01]") {
    smlq_test::LogCapture capture;
    smlq_test::ScratchDatabase db{"backup-nightly"};
    auto telemetry = std::make_shared<core::ITelemetry>();
    auto store = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(store);
    REQUIRE((*store)->save(core::SequentialTraceIdSource::for_index(1), stored_message()).result().has_value());

    app::BackupJob job{std::filesystem::path{db.path()},
                       disk_copy(db.path()),
                       app::available_space,
                       two_am,
                       &utc_calendar,
                       &utc_to_unix,
                       CancelOnSecondSleep{}};
    run_one_pass(job);

    /* The copy is renamed into place only after the integrity check passed, so the name alone is the proof that this
       night's backup is a database the store can open. */
    const auto directory = backup_directory(db);
    REQUIRE(std::filesystem::exists(directory / kToday));
    REQUIRE_FALSE(std::filesystem::exists(directory / fmt::format("{}.part", kToday)));
    REQUIRE(capture.count_lines_containing(spdlog::level::info, "backup: wrote state-2025-12-09.sqlite3 verified") ==
            1);
    REQUIRE(capture.count_lines_containing(spdlog::level::info, "backup: rotation removed=0") == 1);
    REQUIRE(capture.count_lines_containing(spdlog::level::err, "backup: copy failed") == 0);
}

TEST_CASE("E2E-BACKUP-02 the rotation keeps seven daily and four weekly backups", "[app][backup][E2E-BACKUP-02]") {
    smlq_test::LogCapture capture;
    smlq_test::ScratchDatabase db{"backup-rotation"};
    auto telemetry = std::make_shared<core::ITelemetry>();
    auto store = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(store);
    REQUIRE((*store)->save(core::SequentialTraceIdSource::for_index(1), stored_message()).result().has_value());

    /* Twenty nights before this one, plus two files the job never wrote: a name of another shape, and a name of this
       shape whose date is not a date. Neither is a backup of this job, so neither is ever deleted. */
    const auto directory = backup_directory(db);
    REQUIRE(std::filesystem::create_directories(directory));
    seed_backups(directory, 20);
    for (const std::string_view foreign : {"notes.txt", "state-2025-13-40.sqlite3"}) {
        std::ofstream file{directory / foreign, std::ios::binary};
        REQUIRE(file.good());
        file << "not a backup";
    }

    app::BackupJob job{std::filesystem::path{db.path()},
                       disk_copy(db.path()),
                       app::available_space,
                       two_am,
                       &utc_calendar,
                       &utc_to_unix,
                       CancelOnSecondSleep{}};
    run_one_pass(job);

    /* Twenty-one backups: the newest seven days (2025-12-03 … 2025-12-09) and the three Sundays among them
       (2025-12-07, 11-30, 11-23 — four weekly slots, three of them filled), so twelve go. */
    REQUIRE(capture.count_lines_containing(spdlog::level::info, "backup: rotation removed=12") == 1);
    const std::set<std::string> expected{"state-2025-12-09.sqlite3", "state-2025-12-08.sqlite3",
                                         "state-2025-12-07.sqlite3", "state-2025-12-06.sqlite3",
                                         "state-2025-12-05.sqlite3", "state-2025-12-04.sqlite3",
                                         "state-2025-12-03.sqlite3", "state-2025-11-30.sqlite3",
                                         "state-2025-11-23.sqlite3", "notes.txt",
                                         "state-2025-13-40.sqlite3"};
    REQUIRE(names_in(directory) == expected);
    /* A second pass over the same directory deletes nothing: the rotation is a state, not a countdown. */
    REQUIRE(app::rotate_backups(directory, "state", app::kDailyBackups, app::kWeeklyBackups) == 0);
}

TEST_CASE("E2E-BACKUP-03 a copy that fails is one Error and leaves the previous rotation untouched",
          "[app][backup][E2E-BACKUP-03]") {
    smlq_test::LogCapture capture;
    smlq_test::ScratchDatabase db{"backup-failed"};
    auto telemetry = std::make_shared<core::ITelemetry>();
    auto store = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(store);

    const auto directory = backup_directory(db);
    REQUIRE(std::filesystem::create_directories(directory));
    seed_backups(directory, 20);
    const auto seeded = names_in(directory);

    /* What the storage module answers for a copy whose integrity check refused it: the code and the checker's words. */
    const auto refuse = [](const std::filesystem::path&) -> std::expected<void, core::Error> {
        return std::unexpected(core::Error{core::ErrorCode::memory_schema_error,
                                           fmt::format("'state-2025-12-09.sqlite3.part' does not pass its integrity "
                                                       "check: file is not a database")});
    };
    app::BackupJob job{std::filesystem::path{db.path()},
                       refuse,
                       app::available_space,
                       two_am,
                       &utc_calendar,
                       &utc_to_unix,
                       CancelOnSecondSleep{}};
    run_one_pass(job);

    REQUIRE(capture.count_lines_containing(spdlog::level::err, "backup: copy failed [memory_schema_error]") == 1);
    REQUIRE(capture.any_line_contains("does not pass its integrity check"));
    REQUIRE(capture.count_lines_containing(spdlog::level::info, "backup: rotation") == 0);
    REQUIRE(names_in(directory) == seeded);
}

TEST_CASE("app: a backup is skipped, with one Warn, when the volume has no room for the copy", "[app][backup]") {
    smlq_test::LogCapture capture;
    smlq_test::ScratchDatabase db{"backup-ceiling"};
    auto telemetry = std::make_shared<core::ITelemetry>();
    auto store = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(store);

    auto copied = std::make_shared<int>(0);
    const auto copy = [copied](const std::filesystem::path&) -> std::expected<void, core::Error> {
        ++*copied;
        return {};
    };
    app::BackupJob job{std::filesystem::path{db.path()},
                       copy,
                       [](const std::filesystem::path&) { return std::optional<std::uintmax_t>{0}; },
                       two_am,
                       &utc_calendar,
                       &utc_to_unix,
                       CancelOnSecondSleep{}};
    run_one_pass(job);

    REQUIRE(*copied == 0);
    REQUIRE(capture.count_warnings_containing("backup: skipped") == 1);
    REQUIRE(capture.any_line_contains("bytes needed and 0 free"));
    REQUIRE_FALSE(std::filesystem::exists(backup_directory(db) / kToday));
}

TEST_CASE("app: a night's backup is written once, so a restart the same night copies nothing", "[app][backup]") {
    smlq_test::LogCapture capture;
    smlq_test::ScratchDatabase db{"backup-once"};
    auto telemetry = std::make_shared<core::ITelemetry>();
    auto store = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(store);

    auto copied = std::make_shared<int>(0);
    const auto copy = [copied](const std::filesystem::path& destination) -> std::expected<void, core::Error> {
        ++*copied;
        std::ofstream file{destination, std::ios::binary};
        if (!file.good()) return std::unexpected(core::Error{core::ErrorCode::storage_unavailable, "cannot write"});
        file << "copy";
        return {};
    };
    for (int run = 0; run < 2; ++run) {
        app::BackupJob job{std::filesystem::path{db.path()},
                           copy,
                           app::available_space,
                           two_am,
                           &utc_calendar,
                           &utc_to_unix,
                           CancelOnSecondSleep{}};
        run_one_pass(job);
    }

    REQUIRE(*copied == 1);
    REQUIRE(capture.count_lines_containing(spdlog::level::debug,
                                           "backup: state-2025-12-09.sqlite3 is already written") == 1);
}

TEST_CASE("app: the backup a night wrote restores into another directory and reads the conversation back",
          "[app][backup]") {
    smlq_test::ScratchDatabase db{"backup-restore"};
    auto telemetry = std::make_shared<core::ITelemetry>();
    auto store = storage::create_memory_store(db.path(), telemetry);
    REQUIRE(store);
    REQUIRE((*store)->save(core::SequentialTraceIdSource::for_index(1), stored_message()).result().has_value());

    app::BackupJob job{std::filesystem::path{db.path()},
                       disk_copy(db.path()),
                       app::available_space,
                       two_am,
                       &utc_calendar,
                       &utc_to_unix,
                       CancelOnSecondSleep{}};
    run_one_pass(job);

    /* The documented restore: the backup file is copied into the place the database is read from and the store is
       opened on it. Nothing of the original file is beside the copy. */
    const auto restored = std::filesystem::path{db.path()}.parent_path() / "restore" / "state.sqlite3";
    REQUIRE(std::filesystem::create_directories(restored.parent_path()));
    REQUIRE(std::filesystem::copy_file(backup_directory(db) / kToday, restored));
    auto reopened = storage::create_memory_store(restored.string(), telemetry);
    REQUIRE(reopened);
    auto rows = (*reopened)->recent(core::SequentialTraceIdSource::for_index(2), 1000, 10).result();
    REQUIRE(rows);
    REQUIRE(rows->size() == 1);
    REQUIRE(rows->at(0).text == "привет");
}
