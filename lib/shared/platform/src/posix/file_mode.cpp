/** @file file_mode.cpp The POSIX half of restrict_to_owner and file_is_owner_only: a missing file is born 0600 —
    created with O_EXCL, so neither the umask nor a planted symlink decides its mode or its place, and fchmod'ed so
    the owner's read and write survive any umask — and an existing one is chmod'ed, as private_dir.cpp chmods the
    directory. */

#include "platform/file_mode.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace aw::smlq_sfw::platform {

namespace {

/* 0600: the owner reads and writes, and no group or other bit is set. */
constexpr mode_t kOwnerOnly = S_IRUSR | S_IWUSR;
constexpr mode_t kOthers = S_IRWXG | S_IRWXO;

std::error_code last_error() noexcept {
    return {errno, std::generic_category()};
}

} // namespace

std::expected<OwnerOnlyFile, std::error_code> restrict_to_owner(const std::filesystem::path& path) {
    struct stat status{};
    if (::stat(path.c_str(), &status) != 0) {
        const std::error_code error = last_error();
        if (error != std::errc::no_such_file_or_directory) return std::unexpected(error);
        /* Nothing is at `path`: the file is created owner-only in one step. The umask can only clear bits of 0600,
         * and O_EXCL refuses a dangling symlink instead of creating a file wherever it points. */
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg) — open() is variadic by POSIX definition
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, kOwnerOnly);
        if (fd < 0) return std::unexpected(last_error());
        /* A umask that cleared the owner's write bit would leave a log nobody can append to: the mode is 0600 for
         * certain, whatever the process inherited. */
        const std::error_code failed = ::fchmod(fd, kOwnerOnly) == 0 ? std::error_code{} : last_error();
        ::close(fd);
        if (failed) return std::unexpected(failed);
        OwnerOnlyFile created;
        created.created = true;
        return created;
    }

    /* stat() followed a symlink, as fopen will: the file that ends up written is the one restricted. Anything that
     * is not a regular file is left exactly as it is — a directory in the log's place is the caller's to see. */
    if (!S_ISREG(status.st_mode)) {
        const auto kind = S_ISDIR(status.st_mode) ? std::errc::is_a_directory : std::errc::invalid_argument;
        return std::unexpected(std::make_error_code(kind));
    }

    OwnerOnlyFile result;
    result.tightened = (status.st_mode & kOthers) != 0;
    if (::chmod(path.c_str(), kOwnerOnly) != 0) return std::unexpected(last_error());
    return result;
}

std::expected<bool, std::error_code> file_is_owner_only(const std::filesystem::path& path) {
    struct stat status{};
    if (::stat(path.c_str(), &status) != 0) return std::unexpected(last_error());
    if (!S_ISREG(status.st_mode)) return false;
    return (status.st_mode & kOthers) == 0;
}

} // namespace aw::smlq_sfw::platform
