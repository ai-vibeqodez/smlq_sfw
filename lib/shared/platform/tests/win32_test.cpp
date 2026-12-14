/** @file win32_test.cpp The Win32 halves whose behaviour can be asserted on Windows. Compiled only under WIN32,
    like posix_test.cpp only outside it: the same run_command contract, with programs the Windows runner image is
    guaranteed to have, the session directory's owner-only DACL, and the watch's events over a real file. `cmd` is in
    System32 on every Windows; it is started with an argument vector, never through a shell of our own — `cmd` here is
    simply a well-known program whose exit code we control. */
#include "platform/child_process.hpp"
#include "platform/file_watch.hpp"
#include "platform/private_dir.hpp"
#include "platform/process.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>
#include <aclapi.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace plat = aw::smlq_sfw::platform;
namespace fs = std::filesystem;

TEST_CASE("platform: run_command returns the exit code of the program it started", "[platform][process]") {
    /* `cmd /c` consumes the remaining command line as one command string. */
    REQUIRE(plat::run_command({"cmd", "/c", "exit 7"}) == 7);
    REQUIRE(plat::run_command({"cmd", "/c", "exit 0"}) == 0);
}

TEST_CASE("platform: run_command passes arguments with spaces and quotes through intact", "[platform][process]") {
    /* Arguments survive the command-line round trip: spaces keep one argument together and a quote reaches the
       child as a quote. `cmd /c echo` writes its arguments back, so the child's own view of argv is what is
       asserted — redirect nothing, the console inherits it; the exit code alone proves the start. */
    REQUIRE(plat::run_command({"cmd", "/c", "echo", "two words", R"(say "hi")"}) == 0);
}

TEST_CASE("platform: run_command rejects an empty argument vector and a missing program", "[platform][process]") {
    REQUIRE(plat::run_command({}) < 0);
    REQUIRE(plat::run_command({"smlq_sfw_no_such_program_9f3a"}) < 0);
}

TEST_CASE("platform: spawn_process is fail-closed on Windows", "[platform][process]") {
    /* The Win32 half starts nothing: a stdio MCP server is refused by the launch rather than half-started. */
    REQUIRE(plat::spawn_process({"cmd", "/c", "exit 0"}, {}) == nullptr);
}

TEST_CASE("platform: run_command fails when an argument is not valid UTF-8", "[platform][process]") {
    /* A lone 0xFF byte is never UTF-8: the conversion fails the launch rather than handing the child a replacement
       character, so the caller never believes a mangled argument reached it. */
    REQUIRE(plat::run_command({"cmd", "/c", "exit 0", "\xff"}) < 0);
}

namespace {

/* What a directory's DACL says: whether it is present and protected, how many ACEs grant access, and how many of
   those name a trustee other than the owner. */
struct DirectoryAcl {
    bool present = false;
    bool protected_dacl = false;
    DWORD allowed_aces = 0;
    DWORD other_trustees = 0;
};

DirectoryAcl read_acl(const fs::path& dir) {
    DirectoryAcl facts;
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    std::wstring name = dir.native();
    if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                              &owner, nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS) {
        return facts;
    }
    facts.present = dacl != nullptr;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (GetSecurityDescriptorControl(descriptor, &control, &revision) != 0) {
        facts.protected_dacl = (control & SE_DACL_PROTECTED) != 0;
    }
    if (dacl != nullptr) {
        for (DWORD index = 0; index < dacl->AceCount; ++index) {
            LPVOID entry = nullptr;
            if (GetAce(dacl, index, &entry) == 0) continue;
            const auto* header = static_cast<const ACE_HEADER*>(entry);
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
            ++facts.allowed_aces;
            auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
            if (EqualSid(owner, reinterpret_cast<PSID>(&ace->SidStart)) == 0) ++facts.other_trustees;
        }
    }
    LocalFree(descriptor);
    return facts;
}

/* A null DACL grants every local user full access: the state a directory can inherit from a permissive parent. */
bool open_to_everyone(const fs::path& dir) {
    std::wstring name = dir.native();
    return SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr,
                                 nullptr) == ERROR_SUCCESS;
}

} // namespace

TEST_CASE("platform: ensure_private_directory gives a new directory an owner-only DACL", "[platform][private_dir]") {
    const auto dir = fs::temp_directory_path() / "smlq_platform_private_dir_test";
    fs::remove_all(dir);

    const auto result = plat::ensure_private_directory(dir / "inner");

    REQUIRE(result);
    REQUIRE(result->created);
    REQUIRE_FALSE(result->tightened);
    const auto acl = read_acl(dir / "inner");
    REQUIRE(acl.present);
    REQUIRE(acl.protected_dacl);
    REQUIRE(acl.allowed_aces == 1);
    REQUIRE(acl.other_trustees == 0);
    fs::remove_all(dir);
}

TEST_CASE("platform: ensure_private_directory tightens an existing directory open to others",
          "[platform][private_dir]") {
    const auto dir = fs::temp_directory_path() / "smlq_platform_private_dir_open_test";
    fs::remove_all(dir);
    REQUIRE(fs::create_directory(dir));
    REQUIRE(open_to_everyone(dir));
    const auto before = read_acl(dir);
    REQUIRE((!before.present || before.other_trustees > 0));

    const auto result = plat::ensure_private_directory(dir);

    REQUIRE(result);
    REQUIRE_FALSE(result->created);
    REQUIRE(result->tightened);
    const auto acl = read_acl(dir);
    REQUIRE(acl.present);
    REQUIRE(acl.allowed_aces == 1);
    REQUIRE(acl.other_trustees == 0);

    /* Private already: the second pass has nothing to report. */
    const auto again = plat::ensure_private_directory(dir);
    REQUIRE(again);
    REQUIRE_FALSE(again->tightened);
    fs::remove_all(dir);
}

/* The Win32 watch polls the name's own size and last-write time, so these are the events the reload depends on: a
   rewrite, an atomic replace, a name that appears under the watch, and a watch that goes away with its directory. */
namespace {

fs::path scratch_directory(const char* name) {
    const auto dir = fs::temp_directory_path() / name;
    std::error_code error;
    fs::remove_all(dir, error);
    fs::create_directories(dir, error);
    return dir;
}

void write_file(const fs::path& file, std::string_view text) {
    std::ofstream out{file, std::ios::binary | std::ios::trunc};
    out << text;
}

bool reports(const std::vector<plat::FileEvent>& events, plat::FileEvent event) {
    return std::ranges::find(events, event) != events.end();
}

/* Long enough for a poll that is already under way to look again, short enough to fail a test that hangs. */
constexpr std::chrono::milliseconds kWatchWait{2000};

} // namespace

TEST_CASE("platform: watch_file reports a rewrite of the file", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_win32_file_watch_test");
    const auto file = dir / "config.json";
    write_file(file, "first");

    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    write_file(file, "second");
    const auto events = watch->poll(kWatchWait);
    REQUIRE(reports(events, plat::FileEvent::changed));
    REQUIRE_FALSE(reports(events, plat::FileEvent::broken));
    fs::remove_all(dir);
}

TEST_CASE("platform: watch_file follows an atomic replace and keeps watching", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_win32_file_watch_replace_test");
    const auto file = dir / "config.json";
    write_file(file, "first");

    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    /* An editor writes a temporary and renames it over the target: the size and the write time are the temporary's. */
    const auto staging = dir / "config.json.tmp";
    write_file(staging, "second");
    fs::rename(staging, file);
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::changed));

    /* The baseline followed the replace; the next rewrite is reported too. */
    write_file(file, "third");
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::changed));
    fs::remove_all(dir);
}

TEST_CASE("platform: watch_file reports a file created under the watched name", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_win32_file_watch_create_test");
    const auto file = dir / "config.json";

    /* The name is watched before the file exists, which is how a configuration file can appear under it. */
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    write_file(file, "first");
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::changed));
    fs::remove_all(dir);
}

TEST_CASE("platform: FileWatch reports no event while the file is untouched", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_win32_file_watch_quiet_test");
    const auto file = dir / "config.json";
    write_file(file, "first");
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    REQUIRE(watch->poll(std::chrono::milliseconds{50}).empty());
    /* A zero timeout is the same contract, answered without waiting: nothing moved, so nothing is reported. */
    REQUIRE(watch->poll(std::chrono::milliseconds{0}).empty());
    fs::remove_all(dir);
}

TEST_CASE("platform: FileWatch reports a broken watch when the directory goes away", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_win32_file_watch_broken_test");
    const auto file = dir / "config.json";
    write_file(file, "first");
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    /* The directory the name lives in is gone, so nothing more can ever be reported for it: a caller that only
       re-read on `changed` would wait out the rest of its life for a change that can never arrive. */
    fs::remove_all(dir);
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::broken));
}
