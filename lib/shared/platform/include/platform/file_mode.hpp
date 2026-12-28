/** @file file_mode.hpp restrict_to_owner and file_is_owner_only (a file readable by its owner alone) */

#ifndef PLATFORM_FILE_MODE_HPP
#define PLATFORM_FILE_MODE_HPP

#include <expected>
#include <filesystem>
#include <system_error>

namespace aw::smlq_sfw::platform {

/* What restrict_to_owner() found on arrival. */
struct OwnerOnlyFile {
    /* The file did not exist and was created. */
    bool created = false;
    /* It already existed with access for someone other than the owner and was restricted to the owner. */
    bool tightened = false;
};

/** Makes the regular file at `path` one only the owner may read or write, and reports what it had to do. POSIX: a
 *  missing file is created with mode 0600 — whatever the umask, and with no instant in which anyone else can read
 *  it — and an existing regular file is set to exactly 0600, so one the owner had made read-only becomes writable
 *  again. `tightened` reports only cleared group or other bits, so that last change comes without a `Warn`. A
 *  symlink is followed, as fopen follows it; a dangling one is refused and nothing is created where it points. A
 *  path that is not a regular file (a directory, a device) is refused untouched. Windows: not supported
 *  (`std::errc::not_supported`) — the owner-only directory ensure_private_directory() makes is the protection
 *  there. Every failure is reported through the error code. */
[[nodiscard]] std::expected<OwnerOnlyFile, std::error_code> restrict_to_owner(const std::filesystem::path& path);

/** Whether `path` names a regular file whose group and other permission bits are clear (POSIX: mode 0600 or
 *  narrower). A missing path is an error; a path that is not a regular file answers `false`. Windows:
 *  `std::errc::not_supported`. */
[[nodiscard]] std::expected<bool, std::error_code> file_is_owner_only(const std::filesystem::path& path);

} // namespace aw::smlq_sfw::platform

#endif // PLATFORM_FILE_MODE_HPP
