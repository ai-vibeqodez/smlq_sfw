/** @file logger_file_test.cpp The mode OpenFile gives the log file: created owner-only (0600), a missing parent made
    owner-only and an existing one left alone, a 0644 file tightened with one Warn, the file after a rotation still
    owner-only, and a path that cannot be made owner-only refused. POSIX-only: CMake compiles it only where the POSIX
    half of lib/platform is built, because the bits are read through file_is_owner_only(), which the Win32 half
    answers "not supported". */

#include "telemetry/logger.hpp"

#include "platform/fd_stream.hpp"
#include "platform/file_mode.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>
#include <spdlog/spdlog.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace aw::smlq_sfw::telemetry {

namespace {

namespace fs = std::filesystem;
namespace plat = platform;

constexpr auto kOwnerOnly = fs::perms::owner_read | fs::perms::owner_write;
/* 0644: what a previous build left the log file as. */
constexpr auto kWorldReadable =
    fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;
/* 0755: a directory another account may list and enter. */
constexpr auto kShared = fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read |
                         fs::perms::others_exec;

/* Unique per run: two runs of this binary from one build tree never delete each other's scratch. */
struct ScratchLog {
    fs::path dir = fs::temp_directory_path() / fmt::format("smlq_sfw_logger_file_test_{}", ::getpid());
    fs::path file = dir / "service.log";
    /* spdlog keeps the extension: the rotated file is service.1.log. */
    [[nodiscard]] fs::path rotated(std::size_t index) const { return dir / fmt::format("service.{}.log", index); }
    ScratchLog() {
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    ~ScratchLog() { fs::remove_all(dir); }
    ScratchLog(const ScratchLog&) = delete;
    ScratchLog& operator=(const ScratchLog&) = delete;
};

/* The permission bits of `path` as a mode, without the type bits status() may carry. */
fs::perms mode_of(const fs::path& path) {
    return fs::status(path).permissions() & fs::perms::mask;
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::size_t count(const std::string& text, std::string_view needle) {
    std::size_t seen = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
        ++seen;
    }
    return seen;
}

std::size_t sink_count() {
    return spdlog::default_logger()->sinks().size();
}

bool owner_only(const fs::path& file) {
    const auto answer = plat::file_is_owner_only(file);
    REQUIRE(answer);
    return *answer;
}

void make_writable_file(const fs::path& file, fs::perms mode) {
    std::ofstream out{file, std::ios::trunc};
    out << "the previous run\n";
    std::error_code ec;
    fs::permissions(file, mode, fs::perm_options::replace, ec);
    REQUIRE(ec == std::error_code{});
    REQUIRE(mode_of(file) == mode);
}

/* OpenFile() with the console captured: the console sink writes stdout, so what it said is read back. */
std::string open_capturing_console(const fs::path& file, const fs::path& capture_file) {
    const plat::CaptureStream capture(stdout, capture_file);
    REQUIRE(capture.valid());
    Logger::OpenFile(file, 1, 1);
    return capture.contents();
}

/* Sets the process umask for a scope and restores it on every way out, an aborted assertion included. Pinned to 022
   so a red run stays red on a restrictive host: fopen() and mkdir() leave a new file at 0644 and a new directory at
   0755, the modes the fix is there to replace, only under this one. */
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

/* The log carries chat and user ids: the file is the operator's alone to read from the moment it exists, and the
   next start appends to it without widening it. The 0600 of the `logging.file` row in docs/CONFIGURATION.md and of
   RUNTIME.md § Logging. */
TEST_CASE("telemetry: OpenFile creates the log file owner-only", "[telemetry][file]") {
    const UmaskScope usual{0022};
    ScratchLog scratch;
    Logger::Init("test");
    Logger::OpenFile(scratch.file, 1, 1);

    REQUIRE(owner_only(scratch.file));

    Logger::Shutdown();
    Logger::Init("test");
    Logger::OpenFile(scratch.file, 1, 1);
    REQUIRE(owner_only(scratch.file));
    Logger::Shutdown();
}

/* A missing parent holds nothing but this log, so it is made owner-only like every other directory the process
   writes the operator's data into — the 0700 of the `logging.file` row in docs/CONFIGURATION.md. */
TEST_CASE("telemetry: OpenFile makes a missing parent directory owner-only", "[telemetry][file]") {
    const UmaskScope usual{0022};
    ScratchLog scratch;
    const auto leaf = scratch.dir / "logs" / "deeper";
    Logger::Init("test");

    Logger::OpenFile(leaf / "service.log", 1, 1);

    REQUIRE(fs::is_directory(leaf));
    REQUIRE(mode_of(leaf) == fs::perms::owner_all);
    REQUIRE(owner_only(leaf / "service.log"));
    Logger::Shutdown();
}

/* The guard on "never re-mode": a parent that exists keeps its mode, because a host run's logging.file sits in the
   working directory, which is not the log's to tighten. */
TEST_CASE("telemetry: OpenFile leaves an existing parent directory as it is", "[telemetry][file]") {
    ScratchLog scratch;
    const auto existing = scratch.dir / "shared";
    REQUIRE(fs::create_directory(existing));
    std::error_code ec;
    fs::permissions(existing, kShared, fs::perm_options::replace, ec);
    REQUIRE(mode_of(existing) == kShared);
    Logger::Init("test");

    Logger::OpenFile(existing / "service.log", 1, 1);

    REQUIRE(mode_of(existing) == kShared);
    /* And the sink is attached: leaving the directory alone is not the refusal in disguise. */
    REQUIRE(sink_count() == 2);
    Logger::Shutdown();
}

/* A file a previous build left at 0644 is restricted before the sink opens it, and the one Warn says so on the
   console — once: the next start finds it private already and says nothing. */
TEST_CASE("telemetry: OpenFile tightens a 0644 log file with exactly one Warn", "[telemetry][file]") {
    ScratchLog scratch;
    make_writable_file(scratch.file, kWorldReadable);
    Logger::Init("test");

    const auto console = open_capturing_console(scratch.file, scratch.dir / "console.txt");

    REQUIRE(mode_of(scratch.file) == kOwnerOnly);
    REQUIRE(count(console, "warning") == 1);
    REQUIRE(console.contains("restricted to the owner"));
    /* Restricting the mode changes nothing else: the previous run's records are still the file's. */
    REQUIRE(slurp(scratch.file).contains("the previous run"));

    Logger::Shutdown();
    Logger::Init("test");
    const auto again = open_capturing_console(scratch.file, scratch.dir / "console-again.txt");
    REQUIRE(count(again, "warning") == 0);
    REQUIRE(sink_count() == 2);
    Logger::Shutdown();
}

/* Two records past 1 MiB: the second rotates the first away and opens the base name afresh, and the new file is
   owner-only from before its first record, as the old one stays. */
TEST_CASE("telemetry: the file a rotation opens is owner-only", "[telemetry][file]") {
    const UmaskScope usual{0022};
    ScratchLog scratch;
    Logger::Init("test");
    Logger::OpenFile(scratch.file, 1, 2);

    const std::string bulk(std::size_t{1100} * 1024, 'x');
    Info("one {}", bulk);
    Info("two {}", bulk);

    REQUIRE(fs::exists(scratch.rotated(1)));
    REQUIRE(owner_only(scratch.file));
    REQUIRE(owner_only(scratch.rotated(1)));
    Logger::Shutdown();
}

/* A path that cannot be made owner-only gets no file sink at all — fail closed, console only — with one Warn
   naming the refusal; the file the dangling symlink pointed at is never created. */
TEST_CASE("telemetry: a log file that cannot be made owner-only leaves the logger console-only", "[telemetry][file]") {
    ScratchLog scratch;
    const auto target = scratch.dir / "elsewhere.log";
    fs::create_symlink(target, scratch.file);
    Logger::Init("test");

    const auto console = open_capturing_console(scratch.file, scratch.dir / "console.txt");

    REQUIRE(count(console, "warning") == 1);
    REQUIRE(console.contains("no file sink"));
    REQUIRE(sink_count() == 1);
    REQUIRE_FALSE(fs::exists(target));
    Logger::Shutdown();
}

} // namespace aw::smlq_sfw::telemetry
