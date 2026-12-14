/** @file backup.hpp verify_database / backup_database — the integrity check a backup must pass, and the one copy of the
    live database file a backup is */

#ifndef STORAGE_BACKUP_HPP
#define STORAGE_BACKUP_HPP

#include "core/error.hpp"

#include <expected>
#include <string_view>

namespace aw::smlq_sfw::infra::storage {

/* Opens `path` read-only and answers whether SQLite itself reports the file whole: `PRAGMA integrity_check`'s `ok`.
   Anything else is `memory_schema_error` with the checker's own words — `file is not a database` for a file that is not
   one, or the first inconsistency it found. The file is only read: the check never repairs and never writes. */
[[nodiscard]] std::expected<void, core::Error> verify_database(std::string_view path);

/* Copies the live database to `destination` with SQLite's own copy — `VACUUM INTO`, one consistent snapshot that
   includes whatever the write-ahead log still holds — and then verifies the copy with verify_database(). The
   destination must not exist and is removed when the copy or the check fails, so a caller that only renames a
   successful copy into place never shows a half-backup. The source is opened read-only: a backup reads the file, it
   never migrates or writes it. A copy that cannot be made is `storage_unavailable`; a copy that does not pass the
   check is `memory_schema_error`. */
[[nodiscard]] std::expected<void, core::Error> backup_database(std::string_view db_path, std::string_view destination);

} // namespace aw::smlq_sfw::infra::storage

#endif // STORAGE_BACKUP_HPP
