/** @file backup.cpp the nightly backup: one verified copy at local 02:00, then the seven-daily/four-weekly rotation */

#include "wiring/backup.hpp"

#include "platform/private_dir.hpp"
#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <fmt/core.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::app::wiring {

namespace {

/* The hour the copy runs at: one hour before the 03:00 cleanup, so a night's backup holds the messages that night's
   cleanup deletes. */
constexpr int kBackupHour = 2;
constexpr std::string_view kBackupDirectory = "backups";
constexpr std::string_view kSuffix = ".sqlite3";
constexpr std::string_view kPartSuffix = ".part";

std::optional<int> date_field(std::string_view digits, std::size_t from, std::size_t count) {
    int value = 0;
    for (std::size_t index = from; index < from + count; ++index) {
        const char letter = digits.at(index);
        if (letter < '0' || letter > '9') return std::nullopt;
        value = (value * 10) + (letter - '0');
    }
    return value;
}

/* One file this job wrote: the date its name spells, and whether it is the unfinished copy a crash left. */
struct BackupFile {
    std::filesystem::path path;
    std::chrono::sys_days day;
    bool partial = false;
};

/* `<stem>-YYYY-MM-DD.sqlite3`, the name this job gives a night's backup, read back as its date. Any other name in the
   directory is someone else's and answers nothing. */
std::optional<BackupFile> parse_name(const std::filesystem::path& path, std::string_view stem) {
    const std::string name = path.filename().string();
    const std::string prefix = fmt::format("{}-", stem);
    const bool partial = name.ends_with(kPartSuffix);
    const std::string ending = partial ? fmt::format("{}{}", kSuffix, kPartSuffix) : std::string{kSuffix};
    /* Ten characters for the date: `YYYY-MM-DD` cannot be spelled without the two separators, so the length and the
       ending are the first tests. */
    if (name.size() != prefix.size() + 10 + ending.size() || !name.starts_with(prefix) || !name.ends_with(ending)) {
        return std::nullopt;
    }
    const std::string_view date{name.data() + prefix.size(), 10};
    if (date.at(4) != '-' || date.at(7) != '-') return std::nullopt;
    const auto year = date_field(date, 0, 4);
    const auto month = date_field(date, 5, 2);
    const auto day = date_field(date, 8, 2);
    if (!year || !month || !day) return std::nullopt;
    const std::chrono::year_month_day spelled{std::chrono::year{*year},
                                              std::chrono::month{static_cast<unsigned>(*month)},
                                              std::chrono::day{static_cast<unsigned>(*day)}};
    if (!spelled.ok()) return std::nullopt;
    return BackupFile{path, std::chrono::sys_days{spelled}, partial};
}

/* The standard lets a file clock convert through either the system clock's epoch (`to_sys`/`from_sys`) or UTC's
   (`to_utc`/`from_utc`); libstdc++ and libc++ chose the system clock and MSVC chose UTC, so no single one of the two
   names exists on every standard library. The clock is the template parameter so the branch this library lacks stays
   uninstantiated; `utc_clock` is taken from the time point's own clock because libc++ declares it only with its
   experimental tzdb enabled, which the presets do not turn on. */
template <typename Clock>
std::chrono::system_clock::time_point as_system_time(const typename Clock::time_point& written) {
    if constexpr (requires { Clock::to_sys(written); }) {
        return std::chrono::time_point_cast<std::chrono::system_clock::duration>(Clock::to_sys(written));
    } else {
        using UtcClock = decltype(Clock::to_utc(written))::clock;
        return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            UtcClock::to_sys(Clock::to_utc(written)));
    }
}

} // namespace

std::optional<std::uintmax_t> available_space(const std::filesystem::path& directory) {
    std::error_code error;
    const auto info = std::filesystem::space(directory, error);
    if (error) return std::nullopt;
    return info.available;
}

std::size_t rotate_backups(const std::filesystem::path& directory, std::string_view stem, std::size_t keep_daily,
                           std::size_t keep_weekly) {
    std::error_code error;
    std::filesystem::directory_iterator listing{directory, error};
    if (error) return 0;

    std::vector<BackupFile> backups;
    std::vector<std::filesystem::path> partials;
    for (const auto& entry : listing) {
        std::error_code inspection;
        if (!entry.is_regular_file(inspection)) continue;
        auto parsed = parse_name(entry.path(), stem);
        if (!parsed) continue;
        if (parsed->partial) {
            partials.push_back(parsed->path);
        } else {
            backups.push_back(std::move(*parsed));
        }
    }
    std::ranges::sort(backups, [](const BackupFile& left, const BackupFile& right) { return left.day > right.day; });

    std::size_t removed = 0;
    const auto erase = [&removed](const std::filesystem::path& path) {
        std::error_code gone;
        if (std::filesystem::remove(path, gone)) ++removed;
    };
    for (const auto& partial : partials)
        erase(partial);

    /* The newest `keep_daily` are the daily set; the weekly set is the newest `keep_weekly` Sundays, whether or not the
       daily set already holds them. */
    std::size_t weekly = 0;
    for (std::size_t index = 0; index < backups.size(); ++index) {
        const bool sunday = std::chrono::weekday{backups.at(index).day} == std::chrono::Sunday;
        if (index < keep_daily) {
            if (sunday) ++weekly;
            continue;
        }
        if (sunday && weekly < keep_weekly) {
            ++weekly;
            continue;
        }
        erase(backups.at(index).path);
    }
    return removed;
}

std::optional<std::chrono::system_clock::time_point> latest_backup_time(const std::filesystem::path& db_path) {
    const auto directory = db_path.parent_path() / kBackupDirectory;
    std::error_code error;
    std::filesystem::directory_iterator listing{directory, error};
    if (error) return std::nullopt;
    const std::string stem = db_path.stem().string();
    std::optional<std::chrono::system_clock::time_point> newest;
    for (const auto& entry : listing) {
        std::error_code inspection;
        if (!entry.is_regular_file(inspection)) continue;
        const auto parsed = parse_name(entry.path(), stem);
        if (!parsed || parsed->partial) continue;
        const auto written = entry.last_write_time(inspection);
        if (inspection) continue;
        const auto instant = as_system_time<std::filesystem::file_time_type::clock>(written);
        if (!newest || instant > *newest) newest = instant;
    }
    return newest;
}

BackupJob::BackupJob(std::filesystem::path db_path, backup_copy_fn copy, free_space_fn free_space, system_clock_fn now,
                     local_calendar_fn local, local_to_unix_fn to_unix, sleep_fn sleep)
    : db_path_(std::move(db_path)),
      directory_(db_path_.parent_path() / kBackupDirectory),
      stem_(db_path_.stem().string()),
      copy_(std::move(copy)),
      free_space_(std::move(free_space)),
      now_(std::move(now)),
      local_(std::move(local)),
      to_unix_(std::move(to_unix)),
      sleep_(std::move(sleep)) {}

aw::tpl::threading::tasks::Task<void> BackupJob::run(aw::tpl::threading::CancellationToken cancel) {
    while (true) {
        const auto now = now_();
        const auto run_at = next_daily_run(now, kBackupHour, local_, to_unix_);
        const auto wait = std::chrono::ceil<std::chrono::milliseconds>(run_at - now);
        try {
            co_await sleep_(wait, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            co_return;
        }
        take_backup(now_());
    }
}

void BackupJob::take_backup(std::chrono::system_clock::time_point now) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const auto calendar = local_(seconds);
    if (!calendar) {
        tel::Warn("backup: skipped — the host's local calendar is unavailable");
        return;
    }
    if (auto made = platform::ensure_private_directory(directory_); !made) {
        tel::Warn("backup: skipped — backup directory '{}' is not usable: {}", directory_.string(),
                  made.error().message());
        return;
    }
    const auto name =
        fmt::format("{}-{:04d}-{:02d}-{:02d}{}", stem_, calendar->year, calendar->month, calendar->day, kSuffix);
    const auto file = directory_ / name;
    std::error_code inspection;
    if (std::filesystem::exists(file, inspection)) {
        tel::Debug("backup: {} is already written", name);
        return;
    }
    const auto needed = std::filesystem::file_size(db_path_, inspection);
    if (inspection) {
        tel::Warn("backup: skipped — cannot measure '{}': {}", db_path_.string(), inspection.message());
        return;
    }
    const auto available = free_space_(directory_);
    if (!available) {
        tel::Warn("backup: skipped — cannot read the free space of '{}'", directory_.string());
        return;
    }
    if (*available < needed) {
        tel::Warn("backup: skipped — {} bytes needed and {} free on '{}'", needed, *available, directory_.string());
        return;
    }

    /* A copy the check refused is not renamed and the rotation does not run, so what the previous nights produced
       stays exactly as it was. */
    const auto part = directory_ / fmt::format("{}{}", name, kPartSuffix);
    if (auto copied = copy_(part); !copied) {
        tel::Error("backup: copy failed [{}]: {}", copied.error().code_name(), copied.error().message);
        return;
    }
    std::error_code rename_error;
    std::filesystem::rename(part, file, rename_error);
    if (rename_error) {
        std::error_code ignored;
        std::filesystem::remove(part, ignored);
        tel::Warn("backup: cannot move '{}' into place: {}", name, rename_error.message());
        return;
    }
    tel::Info("backup: wrote {} verified", name);
    const auto removed = rotate_backups(directory_, stem_, kDailyBackups, kWeeklyBackups);
    tel::Info("backup: rotation removed={}", removed);
}

} // namespace aw::smlq_sfw::app::wiring
