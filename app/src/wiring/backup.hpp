/** @file backup.hpp BackupJob and rotate_backups — the nightly copy of the one database file, verified and rotated to
    seven daily and four weekly backups */

#ifndef APP_SRC_WIRING_BACKUP_HPP
#define APP_SRC_WIRING_BACKUP_HPP

#include "core/error.hpp"

#include "wiring/schedule.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::app::wiring {

/* Seven daily backups and four weekly ones — MVP Release § Technical Decisions 3, pinned by docs/MEMORY.md and the
   backup job's cases. Contract numbers, not settings. */
inline constexpr std::size_t kDailyBackups = 7;
inline constexpr std::size_t kWeeklyBackups = 4;

/* The one copy a backup is: the database to `destination`, verified before it counts. Production is
   infra::storage::backup_database; a test scripts it. The destination must not exist and a failed copy leaves nothing
   behind, so a caller renames a copy only once it succeeded. */
using backup_copy_fn = std::function<std::expected<void, core::Error>(const std::filesystem::path& destination)>;

/* The free space of a directory, injected so a case reaches the ceiling without filling a disk. Empty is "cannot
   tell", which skips the copy like an answer below the ceiling does. */
using free_space_fn = std::function<std::optional<std::uintmax_t>(const std::filesystem::path& directory)>;

/* The production free space: std::filesystem::space's `available`, or nothing when the directory cannot be read. */
[[nodiscard]] std::optional<std::uintmax_t> available_space(const std::filesystem::path& directory);

/* Deletes what the rotation no longer keeps from `directory` — every file but the newest `keep_daily`, and the newest
   `keep_weekly` Sunday ones even when they are older — and answers how many went. It reads only the names this job
   writes, `<stem>-YYYY-MM-DD.sqlite3`; anything else in the directory belongs to someone else and is never deleted.
   The one exception is a `.part` file, which is what a crash left of an unfinished copy: it is never a backup. */
[[nodiscard]] std::size_t rotate_backups(const std::filesystem::path& directory, std::string_view stem,
                                         std::size_t keep_daily, std::size_t keep_weekly);

/* The write time of the newest verified backup in `<db_path>'s directory>/backups`, or nothing while none exists. It
   reads the same filename shape rotate_backups does and ignores a `.part`; a caller reports the age, never the path. */
[[nodiscard]] std::optional<std::chrono::system_clock::time_point>
latest_backup_time(const std::filesystem::path& db_path);

/* Copies `db_path` into `backups/` beside it once a day, at local 02:00, and rotates what it wrote: one verified
   backup per date, the newest seven kept and the newest four Sundays kept for four weeks. The copy runs one hour
   before the memory cleanup, so a night's backup holds the messages that night's cleanup deletes. */
class BackupJob {
public:
    /* The clock, the host's calendar and the sleeper are the retention job's own seams; the directory is the database's
       own `backups/` child, so a backup and the file it copies always sit on one volume. */
    BackupJob(std::filesystem::path db_path, backup_copy_fn copy, free_space_fn free_space, system_clock_fn now,
              local_calendar_fn local, local_to_unix_fn to_unix, sleep_fn sleep);

    /* Runs until `cancel` fires. The first backup is the next local 02:00, not at start; a copy that is already under
       way when the cancellation lands finishes before the loop returns, because the copy is not a suspension point. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> run(aw::tpl::threading::CancellationToken cancel);

private:
    /* One night's work: the copy, then the rotation. Blocking, on the pool thread that runs the loop, for the time the
       copy takes — the nightly delete beside it is. */
    void take_backup(std::chrono::system_clock::time_point now);

    std::filesystem::path db_path_;
    std::filesystem::path directory_;
    std::string stem_;
    backup_copy_fn copy_;
    free_space_fn free_space_;
    system_clock_fn now_;
    local_calendar_fn local_;
    local_to_unix_fn to_unix_;
    sleep_fn sleep_;
};

} // namespace aw::smlq_sfw::app::wiring

#endif // APP_SRC_WIRING_BACKUP_HPP
