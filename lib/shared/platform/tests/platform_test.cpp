/** @file platform_test.cpp On every host */

#include "platform/console_line.hpp"
#include "platform/console_utf8.hpp"
#include "platform/env.hpp"
#include "platform/fd_stream.hpp"
#include "platform/local_time.hpp"
#include "platform/process.hpp"
#include "platform/secret_string.hpp"
#include "platform/signal.hpp"
#include "platform/terminal_echo.hpp"
#include "platform/wipe_memory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <latch>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace plat = aw::smlq_sfw::platform;

namespace {

/* A signal handler can only reach a global lock-free atomic: this is the one it writes. */
std::atomic<int> g_received{0}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

void record(int sig) noexcept {
    g_received.store(sig, std::memory_order_relaxed);
}

/* The compile-time half of the barrier: a secret has one owner, and reading it means calling view(), so no
   implicit conversion hands the bytes to anything that would copy or store them. */
static_assert(!std::is_copy_constructible_v<plat::SecretString>, "a secret is move-only: one owner at a time");
static_assert(!std::is_copy_assignable_v<plat::SecretString>, "a secret is move-only: one owner at a time");
static_assert(std::is_move_constructible_v<plat::SecretString>);
static_assert(std::is_move_assignable_v<plat::SecretString>);
static_assert(!std::is_convertible_v<const plat::SecretString&, std::string_view>,
              "the value is read through view(), never implicitly");

} // namespace

TEST_CASE("platform: ScopedSignalHandlers routes SIGINT and SIGTERM to the handler and restores the previous ones",
          "[platform][signal]") {
    /* A known previous disposition makes the restore observable. */
    const auto previous = std::signal(SIGTERM, SIG_IGN);
    REQUIRE(previous != SIG_ERR);
    {
        const plat::ScopedSignalHandlers handlers{record};
        g_received.store(0, std::memory_order_relaxed);
        REQUIRE(std::raise(SIGTERM) == 0);
        REQUIRE(g_received.load() == SIGTERM);

        /* SA_RESETHAND consumed the handler on the first delivery; re-arm SIGINT to prove the guard installed
         * both signals, not just the first one raised. */
        g_received.store(0, std::memory_order_relaxed);
        REQUIRE(std::raise(SIGINT) == 0);
        REQUIRE(g_received.load() == SIGINT);
    }
    /* Out of the scope, the disposition we had before is back. */
    REQUIRE(std::signal(SIGTERM, SIG_IGN) == SIG_IGN);
    REQUIRE(std::signal(SIGTERM, previous) != SIG_ERR);
    REQUIRE(std::signal(SIGINT, SIG_DFL) != SIG_ERR);
}

TEST_CASE("platform: reset_signal_handlers_to_default installs SIG_DFL", "[platform][signal]") {
    REQUIRE(std::signal(SIGTERM, SIG_IGN) != SIG_ERR);
    plat::reset_signal_handlers_to_default();
    REQUIRE(std::signal(SIGTERM, SIG_DFL) == SIG_DFL);
}

TEST_CASE("platform: enable_utf8_console is callable and harmless", "[platform][console]") {
    REQUIRE_NOTHROW(plat::enable_utf8_console());
}

TEST_CASE("platform: run_command reports a missing program as a negative exit code", "[platform][process]") {
    REQUIRE(plat::run_command({"smlq_sfw_no_such_binary"}) < 0);
}

TEST_CASE("platform: ScopedEchoOff is a no-op when disabled or without a terminal", "[platform][console]") {
    REQUIRE_NOTHROW(plat::ScopedEchoOff{false});
    REQUIRE_NOTHROW(plat::ScopedEchoOff{true}); /* stdin is not a tty under ctest */
}

TEST_CASE("platform: read_console_line returns nullopt once stop is requested", "[platform][console]") {
    std::stop_source stop;
    stop.request_stop();
    REQUIRE_FALSE(plat::read_console_line(stop.get_token()).has_value());
}

TEST_CASE("platform: read_console_line is interrupted by stop while waiting for input", "[platform][console]") {
    /* Nothing writes stdin here, so the call would spin in its 100 ms poll loop forever without the stop. The
     * assertion runs on the main thread: Catch2 macros must not be used from another thread. */
    std::stop_source stop;
    std::optional<plat::SecretString> result;
    std::latch reading{1};
    std::thread reader([&] {
        reading.count_down();
        result = plat::read_console_line(stop.get_token());
    });
    reading.wait();
    stop.request_stop();
    reader.join();
    REQUIRE_FALSE(result.has_value());
}

/* The one consumer is the nightly schedule: a real instant must come back as itself through the host's own zone,
   whatever it is and whether or not daylight saving is in force. */
TEST_CASE("platform: local civil time round-trips an instant", "[platform][time]") {
    const std::int64_t now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto local = plat::local_calendar(now);
    REQUIRE(local.has_value());
    if (!local) return;
    const auto back = plat::local_time_to_unix(*local);
    REQUIRE(back.has_value());
    if (!back) return;
    REQUIRE(*back == now);
}

/* The nightly backup and retention jobs resolve the host's clock on their own pool threads at start-up: the two
   conversions share libc's process-wide time zone, and every caller must still get the same instant back. */
TEST_CASE("platform: local civil time is safe from several threads at once", "[platform][time]") {
    const std::int64_t now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    constexpr int kThreads = 4;
    constexpr int kRounds = 64;
    std::latch start{1};
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&] {
            start.wait();
            for (int round = 0; round < kRounds; ++round) {
                const auto local = plat::local_calendar(now);
                const auto back = local ? plat::local_time_to_unix(*local) : std::nullopt;
                if (!back || *back != now) failures.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    start.count_down();
    for (auto& worker : workers)
        worker.join();
    REQUIRE(failures.load() == 0);
}

TEST_CASE("platform: the environment is set, read back and removed", "[platform][env]") {
    /* A name no other test or host sets, so an absent value means absent. */
    constexpr std::string_view key = "SMLQ_SFW_PLATFORM_TEST_VALUE";
    REQUIRE_FALSE(plat::get_env(key).has_value());
    REQUIRE(plat::set_env(key, "present"));
    REQUIRE(plat::get_env(key) == std::optional<std::string>{"present"});
    REQUIRE(plat::unset_env(key));
    REQUIRE_FALSE(plat::get_env(key).has_value());
}

TEST_CASE("platform: CaptureStream reads what the C stream wrote and restores it on destruction", "[platform][fd]") {
    const auto file = std::filesystem::temp_directory_path() / "smlq_platform_capture.txt";
    std::string seen;
    {
        const plat::CaptureStream capture(stdout, file);
        REQUIRE(capture.valid());
        REQUIRE(std::fputs("through the descriptor\n", stdout) >= 0);
        seen = capture.contents();
    }
    REQUIRE(seen == "through the descriptor\n");
    /* The temporary file went with the capture, and stdout is itself again: the fd count is back to one. */
    REQUIRE_FALSE(std::filesystem::exists(file));
    REQUIRE(std::fflush(stdout) == 0);
}

TEST_CASE("platform: CaptureStream on an unopenable path is invalid and leaves the stream alone", "[platform][fd]") {
    /* A path under a regular file cannot be created: the capture reports it instead of redirecting anything. */
    const auto blocker = std::filesystem::temp_directory_path() / "smlq_platform_blocker.txt";
    {
        std::ofstream out(blocker);
    }
    const plat::CaptureStream capture(stdout, blocker / "capture.txt");
    REQUIRE_FALSE(capture.valid());
    REQUIRE(capture.contents().empty());
    std::filesystem::remove(blocker);
}

TEST_CASE("platform: CaptureStream on a null stream is inert", "[platform][fd]") {
    /* A caller that lost its FILE* must not have it dereferenced: the capture reports itself invalid, reads
       nothing, and never opens the file. The leftover of a crashed run is cleared first, so "no file" means this
       capture made none. */
    const auto file = std::filesystem::temp_directory_path() / "smlq_platform_capture_null.txt";
    std::error_code ec;
    std::filesystem::remove(file, ec);
    const plat::CaptureStream capture(nullptr, file);
    REQUIRE_FALSE(capture.valid());
    REQUIRE(capture.contents().empty());
    REQUIRE_FALSE(std::filesystem::exists(file));
}

TEST_CASE("platform: wipe_memory zeroes a buffer and treats null or zero as a no-op", "[platform][wipe]") {
    std::string buffer(16, 's');
    plat::wipe_memory(buffer.data(), buffer.size());
    REQUIRE(buffer == std::string(16, '\0'));

    /* A null pointer or an empty range writes nothing, so a handover of an empty secret needs no call-site check. */
    REQUIRE_NOTHROW(plat::wipe_memory(nullptr, 16));
    REQUIRE_NOTHROW(plat::wipe_memory(buffer.data(), 0));
    REQUIRE(buffer == std::string(16, '\0'));
}

TEST_CASE("platform: wipe_string zeroes the owned buffer and leaves the string empty", "[platform][wipe]") {
    std::string secret(24, 's');
    const char* const buffer = secret.data();
    const auto size = secret.size();
    plat::wipe_string(secret);
    /* The wipe itself is the primitive's case: its stores are unobservable by construction. What a test can see is
       that the bytes under the old size are zeroed and the string reads empty. The pointer stays valid — clearing
       does not reallocate. */
    REQUIRE(secret.empty());
    REQUIRE(std::string_view{buffer, size} == std::string(size, '\0'));
}

TEST_CASE("platform: SecretString views its value and leaves the source empty after a move", "[platform][secret]") {
    /* A literal reaches the string_view constructor through an explicit view: `const char*` alone would be
       equally convertible to std::string, so the overload set needs the caller to name what it copies. */
    const plat::SecretString literal{std::string_view{"hunter2"}};
    REQUIRE(literal.view() == "hunter2");
    REQUIRE_FALSE(literal.empty());

    std::string source = "hunter2";
    plat::SecretString from_string{std::move(source)};
    REQUIRE(from_string.view() == "hunter2");
    /* The three checks below read a moved-from object on purpose: the case asserts that every move wipes the
       source, which is the only thing a test can observe about the wipe itself. */
    // NOLINTBEGIN(bugprone-use-after-move,hicpp-invalid-access-moved)
    REQUIRE(source.empty());

    plat::SecretString moved{std::move(from_string)};
    REQUIRE(moved.view() == "hunter2");
    REQUIRE(from_string.empty());

    plat::SecretString assigned;
    REQUIRE(assigned.empty());
    assigned = std::move(moved);
    REQUIRE(assigned.view() == "hunter2");
    REQUIRE(moved.empty());
    // NOLINTEND(bugprone-use-after-move,hicpp-invalid-access-moved)
}
