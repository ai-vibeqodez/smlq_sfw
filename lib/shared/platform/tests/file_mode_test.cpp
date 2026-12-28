/** @file file_mode_test.cpp The POSIX half of restrict_to_owner and file_is_owner_only: a missing file is born 0600
    whatever the umask, an existing 0644 one is tightened once, and a directory and a dangling symlink are refused
    untouched. POSIX-only: CMake compiles it only where the POSIX half of lib/platform is built, since the Win32 half
    answers "not supported" for both. */

#include "platform/file_mode.hpp"

#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

/* POSIX-only behaviour: the mode bits are POSIX's, and the assertions that need a real implementation live in this
 * file, which CMake builds only on POSIX. */

namespace plat = aw::smlq_sfw::platform;
namespace fs = std::filesystem;

namespace {

/* Unique per run: two runs of this binary from one build tree never delete each other's scratch. */
fs::path scratch_directory(const char* name) {
    const auto dir = fs::temp_directory_path() / (std::string{name} + "_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    return dir;
}

/* The permission bits of `path` as a mode, without the type bits status() may carry. */
fs::perms mode_of(const fs::path& path) {
    return fs::status(path).permissions() & fs::perms::mask;
}

constexpr auto kOwnerOnly = fs::perms::owner_read | fs::perms::owner_write;
/* What fopen() leaves a new file at under the usual umask of 022. */
constexpr auto kWorldReadable =
    fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;
constexpr auto kOpenToAll = fs::perms::owner_all | fs::perms::group_all | fs::perms::others_all;

/* Writes `text` into a fresh file from scratch: the truncate-then-write an operator's editor does. */
void write_file(const fs::path& file, std::string_view text) {
    std::ofstream out{file, std::ios::trunc};
    out << text;
}

/* Sets the process umask for a scope and restores it on every way out, an aborted assertion included: a umask left
   behind would change what every later case's files are born as. */
class UmaskScope {
public:
    explicit UmaskScope(mode_t mask)
        : saved_(::umask(mask)) {}
    ~UmaskScope() { static_cast<void>(::umask(saved_)); }
    UmaskScope(const UmaskScope&) = delete;
    UmaskScope& operator=(const UmaskScope&) = delete;

private:
    mode_t saved_ = 0;
};

} // namespace

/* 0600 whatever the umask: fopen() would leave the first file at 0644 under 022, and the umask alone would leave the
   second read-only to its owner. Neither does. */
TEST_CASE("platform: restrict_to_owner creates a missing file as 0600, whatever the umask", "[platform][file_mode]") {
    const auto dir = scratch_directory("smlq_platform_file_mode_test");
    fs::create_directories(dir);
    const UmaskScope usual{0022};

    auto result = plat::restrict_to_owner(dir / "umask-022.log");
    REQUIRE(result);
    REQUIRE(result->created);
    REQUIRE_FALSE(result->tightened);
    REQUIRE(mode_of(dir / "umask-022.log") == kOwnerOnly);

    const UmaskScope no_write{0200};
    result = plat::restrict_to_owner(dir / "umask-200.log");
    REQUIRE(result);
    REQUIRE(result->created);
    REQUIRE(mode_of(dir / "umask-200.log") == kOwnerOnly);
    fs::remove_all(dir);
}

TEST_CASE("platform: restrict_to_owner tightens an existing 0644 file, and once only", "[platform][file_mode]") {
    const auto dir = scratch_directory("smlq_platform_file_mode_test");
    fs::create_directories(dir);
    const auto file = dir / "service.log";
    write_file(file, "a previous run\n");
    std::error_code ec;
    fs::permissions(file, kWorldReadable, fs::perm_options::replace, ec);
    REQUIRE(ec == std::error_code{});
    REQUIRE(mode_of(file) == kWorldReadable);

    const auto result = plat::restrict_to_owner(file);

    REQUIRE(result);
    REQUIRE_FALSE(result->created);
    REQUIRE(result->tightened);
    REQUIRE(mode_of(file) == kOwnerOnly);

    /* Private already: the second pass has nothing to report. */
    const auto again = plat::restrict_to_owner(file);
    REQUIRE(again);
    REQUIRE_FALSE(again->created);
    REQUIRE_FALSE(again->tightened);
    fs::remove_all(dir);
}

/* A directory in a file's place is the caller's to see, not this helper's to re-mode: refused, as it was. */
TEST_CASE("platform: restrict_to_owner refuses a directory and leaves its mode alone", "[platform][file_mode]") {
    const auto dir = scratch_directory("smlq_platform_file_mode_test");
    const auto as_file = dir / "logs";
    fs::create_directories(as_file);
    std::error_code ec;
    fs::permissions(as_file, kOpenToAll, fs::perm_options::replace, ec);
    REQUIRE(mode_of(as_file) == kOpenToAll);

    const auto result = plat::restrict_to_owner(as_file);

    REQUIRE_FALSE(result);
    REQUIRE(result.error() == std::errc::is_a_directory);
    REQUIRE(mode_of(as_file) == kOpenToAll);
    fs::remove_all(dir);
}

/* A dangling symlink names no file to restrict, and creating one where it points would put the operator's log under
   a name somebody else chose: refused, and the target stays missing. */
TEST_CASE("platform: restrict_to_owner refuses a dangling symlink and creates nothing where it points",
          "[platform][file_mode]") {
    const auto dir = scratch_directory("smlq_platform_file_mode_test");
    fs::create_directories(dir);
    const auto target = dir / "elsewhere.log";
    const auto link = dir / "service.log";
    fs::create_symlink(target, link);

    const auto result = plat::restrict_to_owner(link);

    REQUIRE_FALSE(result);
    REQUIRE(result.error() == std::errc::file_exists);
    REQUIRE_FALSE(fs::exists(target));
    REQUIRE(fs::is_symlink(link));
    fs::remove_all(dir);
}

/* The bits are the whole answer: a 0644 file — what a previous build left behind — is not owner-only until it is
   restricted, a 0600 file and a narrower one are, a directory is not a file to be either, and a missing path is an
   error rather than "false". */
TEST_CASE("platform: file_is_owner_only reads the group and other bits of a regular file", "[platform][file_mode]") {
    const auto dir = scratch_directory("smlq_platform_file_mode_test");
    fs::create_directories(dir);
    const auto created = dir / "created.log";
    const auto tightened = dir / "tightened.log";
    const auto narrower = dir / "narrower.log";
    write_file(tightened, "x");
    write_file(narrower, "x");
    std::error_code ec;
    fs::permissions(tightened, kWorldReadable, fs::perm_options::replace, ec);
    fs::permissions(narrower, fs::perms::owner_read, fs::perm_options::replace, ec);

    auto answer = plat::file_is_owner_only(tightened);
    REQUIRE(answer);
    REQUIRE_FALSE(*answer);

    REQUIRE(plat::restrict_to_owner(created));
    REQUIRE(plat::restrict_to_owner(tightened));
    for (const auto* name : {"created.log", "tightened.log", "narrower.log"}) {
        answer = plat::file_is_owner_only(dir / name);
        REQUIRE(answer);
        REQUIRE(*answer);
    }

    answer = plat::file_is_owner_only(dir);
    REQUIRE(answer);
    REQUIRE_FALSE(*answer);

    answer = plat::file_is_owner_only(dir / "missing.log");
    REQUIRE_FALSE(answer);
    REQUIRE(answer.error() == std::errc::no_such_file_or_directory);
    fs::remove_all(dir);
}
