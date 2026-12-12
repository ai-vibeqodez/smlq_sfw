/** @file posix_test.cpp Only where the POSIX half is compiled */

#include "platform/console_line.hpp"
#include "platform/file_watch.hpp"
#include "platform/private_dir.hpp"
#include "platform/process.hpp"
#include "platform/secret_string.hpp"
#include "platform/tcp_stream.hpp"

#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <optional>
#include <signal.h> // NOLINT(hicpp-deprecated-headers,modernize-deprecated-headers)
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

/* POSIX-only behaviour: these helpers are backed by poll()/posix_spawnp()/chmod()/waitpid()/the BSD sockets here,
 * and the assertions that need a real implementation live in this file, which CMake builds only on POSIX. */

namespace plat = aw::smlq_sfw::platform;
namespace fs = std::filesystem;

TEST_CASE("platform: run_command returns the exit code of the program it started", "[platform][process]") {
    REQUIRE(plat::run_command({"true"}) == 0);
    REQUIRE(plat::run_command({"false"}) == 1);
}

TEST_CASE("platform: run_command rejects an empty argument vector", "[platform][process]") {
    REQUIRE(plat::run_command({}) < 0);
}

/* ── TcpStream, against a listener on the loopback interface ── */

namespace {

/* A listener bound to a port the OS picks, so two test trees never share one. */
class LoopbackListener {
public:
    /* The socket API takes every address as `sockaddr*` whatever its concrete family: its cast, not this file's. */
    LoopbackListener()
        : handle_(::socket(AF_INET, SOCK_STREAM, 0)) {
        REQUIRE(handle_ >= 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        REQUIRE(::bind(handle_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE(::listen(handle_, 4) == 0);
        socklen_t length = sizeof(address);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        REQUIRE(::getsockname(handle_, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        port_ = ::ntohs(address.sin_port);
    }
    ~LoopbackListener() { ::close(handle_); }
    LoopbackListener(const LoopbackListener&) = delete;
    LoopbackListener& operator=(const LoopbackListener&) = delete;

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
    [[nodiscard]] int handle() const noexcept { return handle_; }

private:
    int handle_ = -1;
    std::uint16_t port_ = 0;
};

constexpr auto kConnect = std::chrono::milliseconds{2000};
constexpr auto kSlice = std::chrono::milliseconds{30};

} // namespace

TEST_CASE("platform: a TCP stream answers a refused port and an unknown name with the OS's error, never a timeout",
          "[platform][tcp]") {
    /* A port nothing listens on: the one the listener had, once it is gone. */
    std::uint16_t closed_port = 0;
    {
        const LoopbackListener listener;
        closed_port = listener.port();
    }
    auto refused = plat::TcpStream::connect("127.0.0.1", closed_port, kConnect, kSlice);
    REQUIRE_FALSE(refused);
    REQUIRE(refused.error() == std::errc::connection_refused);

    /* A name that cannot resolve is answered before any socket is made. */
    auto unknown = plat::TcpStream::connect("no such host", closed_port, kConnect, kSlice);
    REQUIRE_FALSE(unknown);
    REQUIRE(unknown.error() == std::errc::host_unreachable);
}

TEST_CASE("platform: a TCP stream sends all it is given, reads what comes back, and sees the peer close",
          "[platform][tcp]") {
    const LoopbackListener listener;
    /* The peer echoes five bytes and hangs up. No assertion runs on this thread — a fatal one off the main thread
       would end the process — so a peer that fails simply hangs up and the client's assertions report it. */
    std::thread echo([&] {
        const int peer = ::accept(listener.handle(), nullptr, nullptr);
        if (peer < 0) return;
        std::array<char, 16> buffer{};
        std::size_t seen = 0;
        while (seen < 5) {
            const ssize_t got = ::recv(peer, buffer.data() + seen, buffer.size() - seen, 0);
            if (got <= 0) break;
            seen += static_cast<std::size_t>(got);
        }
        if (seen == 5) static_cast<void>(::send(peer, buffer.data(), 5, 0));
        ::close(peer);
    });
    auto stream = plat::TcpStream::connect("127.0.0.1", listener.port(), kConnect, kSlice);
    REQUIRE(stream);
    REQUIRE(stream->write_all("hello"));
    std::string echoed;
    std::array<char, 16> buffer{};
    while (echoed.size() < 5) {
        auto got = stream->read_some(buffer.data(), buffer.size());
        REQUIRE(got);
        REQUIRE(*got > 0);
        echoed.append(buffer.data(), *got);
    }
    REQUIRE(echoed == "hello");
    /* The echo is all there was: the next read reports the close, not an error. */
    auto end = stream->read_some(buffer.data(), buffer.size());
    REQUIRE(end);
    REQUIRE(*end == 0);
    echo.join();
}

TEST_CASE("platform: a TCP stream read that waits past its timeout copies nothing and reads on afterwards",
          "[platform][tcp]") {
    const LoopbackListener listener;
    /* The peer answers late: after the slice the client waits, so the first read runs out. */
    std::thread late([&] {
        const int peer = ::accept(listener.handle(), nullptr, nullptr);
        if (peer < 0) return;
        std::this_thread::sleep_for(kSlice * 4);
        static_cast<void>(::send(peer, "late", 4, 0));
        ::close(peer);
    });
    auto stream = plat::TcpStream::connect("127.0.0.1", listener.port(), kConnect, kSlice);
    REQUIRE(stream);
    std::array<char, 16> buffer{};
    const auto started = std::chrono::steady_clock::now();
    auto first = stream->read_some(buffer.data(), buffer.size());
    REQUIRE_FALSE(first);
    REQUIRE(first.error() == std::errc::timed_out);
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::seconds{5});

    /* A timed-out read is a tick, not the end: the answer arrives on a later one, and no other error comes. */
    std::string answered;
    while (answered.size() < 4) {
        auto got = stream->read_some(buffer.data(), buffer.size());
        INFO("read error: " << (got ? "none" : got.error().message()));
        if (got) {
            REQUIRE(*got > 0);
            answered.append(buffer.data(), *got);
        } else {
            REQUIRE(got.error() == std::errc::timed_out);
        }
    }
    REQUIRE(answered == "late");
    late.join();
}

namespace {

/* A signal handler reaches lock-free state only: this is the counter it bumps. */
std::atomic<int> g_alarms{0}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

void count_alarm(int) noexcept {
    g_alarms.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

TEST_CASE("platform: run_command retries waitpid after a signal interrupts it", "[platform][process]") {
    /* The handler is installed without SA_RESTART, like the shutdown handlers the application installs: the timer
     * stops waitpid with EINTR while the child is still running, and the child would go unreaped without the retry
     * — the very zombie that a nested waitpid cannot see. The child lives a second, the alarm arrives after 100 ms:
     * comfortably inside the wait on any runner. */
    struct sigaction action{};
    action.sa_handler = count_alarm;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    struct sigaction previous{};
    REQUIRE(::sigaction(SIGALRM, &action, &previous) == 0);

    g_alarms.store(0, std::memory_order_relaxed);
    struct itimerval timer{};
    timer.it_value.tv_usec = 100'000;
    REQUIRE(::setitimer(ITIMER_REAL, &timer, nullptr) == 0);

    const int code = plat::run_command({"sh", "-c", "sleep 1"});

    timer.it_value = {};
    timer.it_interval = {};
    REQUIRE(::setitimer(ITIMER_REAL, &timer, nullptr) == 0);
    REQUIRE(::sigaction(SIGALRM, &previous, nullptr) == 0);

    REQUIRE(code == 0);
    REQUIRE(g_alarms.load() == 1);
}

namespace {

fs::path scratch_directory(const char* name) {
    const auto dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    return dir;
}

/* The permission bits of `dir` as a mode, without the type bits status() may carry. */
fs::perms mode_of(const fs::path& dir) {
    return fs::status(dir).permissions() & fs::perms::mask;
}

constexpr auto kOpenToAll = fs::perms::owner_all | fs::perms::group_all | fs::perms::others_all;

} // namespace

TEST_CASE("platform: ensure_private_directory creates the directory as 0700", "[platform][private_dir]") {
    const auto dir = scratch_directory("smlq_platform_private_dir_test");

    const auto result = plat::ensure_private_directory(dir / "inner");

    REQUIRE(result);
    REQUIRE(result->created);
    REQUIRE_FALSE(result->tightened);
    REQUIRE(mode_of(dir / "inner") == fs::perms::owner_all);
    fs::remove_all(dir);
}

TEST_CASE("platform: ensure_private_directory restricts an existing directory open to others",
          "[platform][private_dir]") {
    const auto dir = scratch_directory("smlq_platform_private_dir_test");
    REQUIRE(fs::create_directory(dir));
    std::error_code ec;
    fs::permissions(dir, kOpenToAll, fs::perm_options::replace, ec);
    REQUIRE(ec == std::error_code{});
    REQUIRE(mode_of(dir) == kOpenToAll);

    const auto result = plat::ensure_private_directory(dir);

    REQUIRE(result);
    REQUIRE_FALSE(result->created);
    REQUIRE(result->tightened);
    REQUIRE(mode_of(dir) == fs::perms::owner_all);

    /* Private already: the second pass has nothing to report. */
    const auto again = plat::ensure_private_directory(dir);
    REQUIRE(again);
    REQUIRE_FALSE(again->created);
    REQUIRE_FALSE(again->tightened);
    fs::remove_all(dir);
}

TEST_CASE("platform: ensure_private_directory reports a regular file in its place", "[platform][private_dir]") {
    const auto file = scratch_directory("smlq_platform_private_dir_file_test");
    std::ofstream{file} << "not a directory";

    const auto result = plat::ensure_private_directory(file);

    REQUIRE_FALSE(result);
    REQUIRE(fs::is_regular_file(file)); /* nothing was replaced or removed */
    fs::remove_all(file);
}

namespace {

/* Feeds `input` to read_console_line through a pipe and returns what it read; nullopt when it read nothing.
 * fds[0] is the read end, fds[1] the write end. */
std::optional<plat::SecretString> read_from_pipe(const std::string& input) {
    std::array<int, 2> fds{};
    REQUIRE(::pipe(fds.data()) == 0);
    REQUIRE(::write(std::get<1>(fds), input.data(), input.size()) == static_cast<ssize_t>(input.size()));
    ::close(std::get<1>(fds));

    const int saved_stdin = ::dup(STDIN_FILENO);
    REQUIRE(saved_stdin >= 0);
    REQUIRE(::dup2(std::get<0>(fds), STDIN_FILENO) == STDIN_FILENO);
    ::close(std::get<0>(fds));

    auto line = plat::read_console_line(std::stop_source{}.get_token());

    REQUIRE(::dup2(saved_stdin, STDIN_FILENO) == STDIN_FILENO);
    ::close(saved_stdin);
    return line;
}

} // namespace

TEST_CASE("platform: read_console_line reads a line from a pipe and strips CRLF", "[platform][console]") {
    const auto line = read_from_pipe("hello\r\n");
    /* One expression: the lint follows the short-circuit, not a REQUIRE on a line above. */
    REQUIRE((line.has_value() && line->view() == "hello"));
}

TEST_CASE("platform: read_console_line returns nullopt at end of input", "[platform][console]") {
    REQUIRE_FALSE(read_from_pipe("").has_value());
}

/* 1 KiB is the bound: the longest accepted answer is exactly that, one more byte is a paste accident. */
TEST_CASE("platform: read_console_line refuses a line longer than 1 KiB", "[platform][console]") {
    const auto at_limit = read_from_pipe(std::string(1024, 'x') + "\r\n");
    REQUIRE((at_limit.has_value() && at_limit->view().size() == 1024));
    REQUIRE_FALSE(read_from_pipe(std::string(1025, 'x') + "\r\n").has_value());
}

namespace {

/* Writes `text` over `file` from scratch: the truncate-then-write an operator's editor does to it. */
void write_file(const fs::path& file, std::string_view text) {
    std::ofstream out{file, std::ios::trunc};
    out << text;
}

/* The lowest free descriptor. dup() hands out the lowest one available, so a descriptor a watch leaked pushes the
   next answer up by as many as leaked: the leak is visible without knowing which number the watcher holds. */
int lowest_free_fd() {
    const int fd = ::dup(STDIN_FILENO);
    if (fd < 0) return -1;
    static_cast<void>(::close(fd));
    return fd;
}

bool reports(const std::vector<plat::FileEvent>& events, plat::FileEvent event) {
    return std::ranges::find(events, event) != events.end();
}

/* Long enough for a queue that is already full to be read on any runner, short enough to fail a test that hangs. */
constexpr std::chrono::milliseconds kWatchWait{2000};

} // namespace

TEST_CASE("platform: watch_file reports a rewrite of the file", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_test");
    fs::create_directories(dir);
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
    const auto dir = scratch_directory("smlq_platform_file_watch_replace_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";
    write_file(file, "first");

    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    /* An editor writes a temporary and renames it over the target: the watched name gains a new inode. */
    const auto staging = dir / "config.json.tmp";
    write_file(staging, "second");
    fs::rename(staging, file);
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::changed));

    /* The replace swapped the inode; a watch that had named the old file would be silent from here on. */
    write_file(file, "third");
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::changed));
    fs::remove_all(dir);
}

TEST_CASE("platform: watch_file reports a file created under the watched name", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_create_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";

    /* The name is watched before the file exists, which is how a configuration file can appear under it. */
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    write_file(file, "first");
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::changed));
    fs::remove_all(dir);
}

TEST_CASE("platform: FileWatch reports no event while the file is untouched", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_quiet_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";
    write_file(file, "first");
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    REQUIRE(watch->poll(std::chrono::milliseconds{50}).empty());
    /* A zero timeout is the same contract, answered without waiting: nothing was queued, so nothing is reported. */
    REQUIRE(watch->poll(std::chrono::milliseconds{0}).empty());
    fs::remove_all(dir);
}

TEST_CASE("platform: FileWatch reports every queued event, not just the first", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_burst_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";
    write_file(file, "first");
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    /* Three rewrites queued before the first poll: one read() of the queue holds them all, and a poll that stopped at
       the first record would report one change for three. */
    for (int i = 0; i < 3; ++i)
        write_file(file, "written");
    const auto events = watch->poll(kWatchWait);
    REQUIRE(reports(events, plat::FileEvent::changed));
    REQUIRE(std::ranges::count(events, plat::FileEvent::changed) >= 2);

    /* The queue was drained by that one call, so the next one has nothing left to find. */
    REQUIRE(watch->poll(std::chrono::milliseconds{0}).empty());
    fs::remove_all(dir);
}

TEST_CASE("platform: watch_file leaks no descriptor across create and destroy", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_leak_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";
    write_file(file, "first");

    const int baseline = lowest_free_fd();
    REQUIRE(baseline >= 0);
    for (int i = 0; i < 64; ++i) {
        auto watch = plat::watch_file(file);
        REQUIRE(watch);
    }
    /* Each watch above went out of scope closed; a descriptor left open per iteration shows up as a higher number. */
    REQUIRE(lowest_free_fd() == baseline);
    fs::remove_all(dir);
}

TEST_CASE("platform: watch_file reports what it cannot watch", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_error_test");
    fs::create_directories(dir);

    /* A directory that is not there is not something the host can watch. */
    REQUIRE_FALSE(plat::watch_file(dir / "missing" / "config.json"));

    /* A path that names no file at all — the trailing separator leaves the name empty. */
    REQUIRE_FALSE(plat::watch_file(fs::path{dir.string() + "/"}));
    fs::remove_all(dir);
}

TEST_CASE("platform: FileWatch reports a broken watch when the directory goes away", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_broken_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";
    write_file(file, "first");
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    /* The directory the watch lives in is gone, so nothing more can ever be reported for the file: a caller that
       only re-read on `changed` would wait out the rest of its life for a change that can never arrive. */
    fs::remove_all(dir);
    REQUIRE(reports(watch->poll(kWatchWait), plat::FileEvent::broken));
}

TEST_CASE("platform: a moved-from FileWatch reports a broken watch", "[platform][file_watch]") {
    const auto dir = scratch_directory("smlq_platform_file_watch_moved_test");
    fs::create_directories(dir);
    const auto file = dir / "config.json";
    write_file(file, "first");
    auto watch = plat::watch_file(file);
    REQUIRE(watch);

    const plat::FileWatch moved = std::move(*watch);
    /* The descriptor went with the new owner: the old value has nothing to poll and says so rather than waiting. */
    REQUIRE(reports(watch->poll(std::chrono::milliseconds{0}), plat::FileEvent::broken));
    fs::remove_all(dir);
}
