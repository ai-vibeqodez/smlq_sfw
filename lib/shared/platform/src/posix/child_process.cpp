/** @file child_process.cpp The POSIX half of ChildProcess: posix_spawnp with pipes, a stderr drain on a thread, poll
    deadlines on read and write, and SIGTERM → SIGKILL → waitpid on terminate */

#include "platform/child_process.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

namespace aw::smlq_sfw::platform {

namespace {

constexpr auto kWaitSlice = std::chrono::milliseconds{5};
constexpr auto kDrainSlice = std::chrono::milliseconds{200};
constexpr std::size_t kReadBuffer = 4096;

[[nodiscard]] std::error_code errc(std::errc code) {
    return std::make_error_code(code);
}

/* The most a poll may wait for a deadline that has not passed yet. */
[[nodiscard]] int poll_timeout(std::chrono::steady_clock::time_point deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return 0;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    return static_cast<int>(
        std::max<std::int64_t>(1, std::min<std::int64_t>(remaining, std::numeric_limits<int>::max())));
}

void close_fd(int& fd) noexcept {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

/* A write to a pipe whose reader has gone raises SIGPIPE, which would kill the bot before `write` returned EPIPE.
   The signal is blocked on this thread for the duration and any one it raised is consumed before the mask returns —
   never left pending for the rest of the process. */
class SigpipeBlock {
public:
    SigpipeBlock() {
        sigemptyset(&set_);
        sigaddset(&set_, SIGPIPE);
        ::pthread_sigmask(SIG_BLOCK, &set_, &previous_);
    }
    ~SigpipeBlock() {
        timespec zero{};
        while (::sigtimedwait(&set_, nullptr, &zero) == SIGPIPE) {
        }
        ::pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
    }
    SigpipeBlock(const SigpipeBlock&) = delete;
    SigpipeBlock& operator=(const SigpipeBlock&) = delete;

private:
    sigset_t set_{};
    sigset_t previous_{};
};

/* One pipe and the two ends it owns; each end is released with take_* so the parent keeps exactly the ones it needs. */
class PipeFds {
public:
    PipeFds() {
        std::array<int, 2> pipe_fds{-1, -1};
        if (::pipe(pipe_fds.data()) != 0) return;
        read_ = pipe_fds.at(0);
        write_ = pipe_fds.at(1);
        for (const int fd : pipe_fds) {
            /* fcntl is variadic, as POSIX declares it. */
            const int flags = ::fcntl(fd, F_GETFD); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
            const int set = flags < 0 ? -1
                                      : ::fcntl(fd, F_SETFD, // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
                                                flags | FD_CLOEXEC);
            if (set != 0) {
                close_fd(read_);
                close_fd(write_);
                return;
            }
        }
    }
    ~PipeFds() {
        close_fd(read_);
        close_fd(write_);
    }
    PipeFds(const PipeFds&) = delete;
    PipeFds& operator=(const PipeFds&) = delete;

    [[nodiscard]] bool ok() const noexcept { return read_ >= 0 && write_ >= 0; }
    [[nodiscard]] int read_end() const noexcept { return read_; }
    [[nodiscard]] int write_end() const noexcept { return write_; }
    [[nodiscard]] int take_read() noexcept { return std::exchange(read_, -1); }
    [[nodiscard]] int take_write() noexcept { return std::exchange(write_, -1); }

private:
    int read_ = -1;
    int write_ = -1;
};
/* `env` plus this process's PATH and nothing else: the parent's other variables never reach the child. A configured
   PATH wins over the inherited one. */
[[nodiscard]] std::vector<std::string> child_environment(const std::map<std::string, std::string>& env) {
    std::vector<std::string> entries;
    entries.reserve(env.size() + 1U);
    bool has_path = false;
    for (const auto& [name, value] : env) {
        if (name == "PATH") has_path = true;
        auto entry = name;
        entry += '=';
        entry += value;
        entries.push_back(std::move(entry));
    }
    if (!has_path) {
        for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
            const std::string_view text{*entry};
            if (text.starts_with("PATH=")) {
                entries.emplace_back(text);
                break;
            }
        }
    }
    return entries;
}

class PosixChild final : public ChildProcess {
public:
    PosixChild(pid_t pid, int stdin_fd, int stdout_fd, int stderr_fd)
        : pid_(pid),
          stdin_fd_(stdin_fd),
          stdout_fd_(stdout_fd),
          stderr_fd_(stderr_fd) {}

    ~PosixChild() override {
        terminate(std::chrono::milliseconds{0});
        drain_stop_.store(true, std::memory_order_relaxed);
        if (drain_.joinable()) drain_.join();
        close_stdin();
        close_fd(stdout_fd_);
        close_fd(stderr_fd_);
    }

    PosixChild(const PosixChild&) = delete;
    PosixChild& operator=(const PosixChild&) = delete;

    std::expected<void, std::error_code> write(std::string_view bytes,
                                               std::chrono::steady_clock::time_point deadline) override {
        std::scoped_lock lock(write_mutex_);
        const SigpipeBlock block;
        std::size_t sent = 0;
        while (sent < bytes.size()) {
            if (stdin_fd_ < 0) return std::unexpected(errc(std::errc::broken_pipe));
            pollfd ready{stdin_fd_, POLLOUT, 0};
            const int rc = ::poll(&ready, 1, poll_timeout(deadline));
            if (rc < 0) {
                if (errno == EINTR) continue;
                return std::unexpected(errc(std::errc::io_error));
            }
            if (rc == 0) return std::unexpected(errc(std::errc::timed_out));
            if ((ready.revents & POLLNVAL) != 0) return std::unexpected(errc(std::errc::broken_pipe));
            const ssize_t written = ::write(stdin_fd_, bytes.data() + sent, bytes.size() - sent);
            if (written < 0) {
                if (errno == EINTR) continue;
                if (errno == EPIPE) return std::unexpected(errc(std::errc::broken_pipe));
                return std::unexpected(errc(std::errc::io_error));
            }
            sent += static_cast<std::size_t>(written);
        }
        return {};
    }

    std::expected<std::size_t, std::error_code> read(std::string& out, std::size_t max_bytes,
                                                     std::chrono::steady_clock::time_point deadline) override {
        if (max_bytes == 0) return 0;
        std::array<char, kReadBuffer> buffer{};
        const std::size_t want = std::min(max_bytes, buffer.size());
        while (true) {
            pollfd ready{stdout_fd_, POLLIN, 0};
            const int rc = ::poll(&ready, 1, poll_timeout(deadline));
            if (rc < 0) {
                if (errno == EINTR) continue;
                return std::unexpected(errc(std::errc::io_error));
            }
            if (rc == 0) return std::unexpected(errc(std::errc::timed_out));
            if ((ready.revents & POLLNVAL) != 0) return std::unexpected(errc(std::errc::io_error));
            const ssize_t got = ::read(stdout_fd_, buffer.data(), want);
            if (got < 0) {
                if (errno == EINTR) continue;
                return std::unexpected(errc(std::errc::io_error));
            }
            if (got == 0) return 0;
            out.append(buffer.data(), static_cast<std::size_t>(got));
            return static_cast<std::size_t>(got);
        }
    }

    bool terminate(std::chrono::milliseconds grace) override {
        close_stdin();
        std::scoped_lock lock(wait_mutex_);
        if (reaped_) return true;
        ::kill(pid_, SIGTERM);
        if (wait_locked(grace)) return true;
        ::kill(pid_, SIGKILL);
        return reap_blocking_locked();
    }

    bool wait(std::chrono::milliseconds timeout) override {
        std::scoped_lock lock(wait_mutex_);
        return wait_locked(timeout);
    }

    [[nodiscard]] std::uint64_t stderr_bytes() const override { return stderr_bytes_.load(std::memory_order_relaxed); }

    /* Starts the stderr drain; called once the fds are set. */
    void start_drain() {
        drain_ = std::thread([this] { drain_stderr(); });
    }

private:
    /* Both callers hold wait_mutex_. */
    bool wait_locked(std::chrono::milliseconds timeout) {
        if (reaped_) return true;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true) {
            if (reap_once_locked()) return true;
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(kWaitSlice);
        }
    }

    bool reap_blocking_locked() {
        if (reaped_) return true;
        while (true) {
            int status = 0;
            const pid_t got = ::waitpid(pid_, &status, 0);
            if (got == pid_) {
                reaped_ = true;
                return true;
            }
            if (got < 0 && errno == EINTR) continue;
            if (got < 0 && errno == ECHILD) {
                reaped_ = true;
                return true;
            }
            return false;
        }
    }

    bool reap_once_locked() {
        int status = 0;
        const pid_t got = ::waitpid(pid_, &status, WNOHANG);
        if (got == pid_) {
            reaped_ = true;
            return true;
        }
        if (got < 0 && errno == ECHILD) {
            reaped_ = true;
            return true;
        }
        return false;
    }

    void close_stdin() {
        std::scoped_lock lock(write_mutex_);
        close_fd(stdin_fd_);
    }

    void drain_stderr() {
        std::array<char, kReadBuffer> buffer{};
        while (!drain_stop_.load(std::memory_order_relaxed)) {
            pollfd ready{stderr_fd_, POLLIN, 0};
            const int rc = ::poll(&ready, 1, static_cast<int>(kDrainSlice.count()));
            if (rc < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (rc == 0) continue;
            if ((ready.revents & (POLLERR | POLLNVAL)) != 0) return;
            const ssize_t got = ::read(stderr_fd_, buffer.data(), buffer.size());
            if (got > 0) {
                stderr_bytes_.fetch_add(static_cast<std::uint64_t>(got), std::memory_order_relaxed);
                continue;
            }
            if (got == 0) return;
            if (errno != EINTR) return;
        }
    }

    pid_t pid_ = -1;
    int stdin_fd_ = -1;
    int stdout_fd_ = -1;
    int stderr_fd_ = -1;
    std::mutex write_mutex_;
    std::mutex wait_mutex_;
    bool reaped_ = false;
    std::atomic<bool> drain_stop_{false};
    std::atomic<std::uint64_t> stderr_bytes_{0};
    /* Declared last: its destructor runs first, so the drain is stopped before the fds are closed. */
    std::thread drain_;
};

} // namespace

std::unique_ptr<ChildProcess> spawn_process(std::vector<std::string> argv,
                                            const std::map<std::string, std::string>& env) {
    try {
        if (argv.empty() || argv.front().empty()) return nullptr;
        PipeFds in;
        PipeFds out;
        PipeFds err;
        if (!in.ok() || !out.ok() || !err.ok()) return nullptr;

        auto entries = child_environment(env);
        std::vector<char*> envp;
        envp.reserve(entries.size() + 1U);
        for (auto& entry : entries)
            envp.push_back(entry.data());
        envp.push_back(nullptr);

        std::vector<char*> args;
        args.reserve(argv.size() + 1U);
        for (auto& arg : argv)
            args.push_back(arg.data());
        args.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        if (posix_spawn_file_actions_init(&actions) != 0) return nullptr;
        bool actions_ok = true;
        const auto add = [&](int rc) {
            if (rc != 0) actions_ok = false;
        };
        add(posix_spawn_file_actions_adddup2(&actions, in.read_end(), STDIN_FILENO));
        add(posix_spawn_file_actions_adddup2(&actions, out.write_end(), STDOUT_FILENO));
        add(posix_spawn_file_actions_adddup2(&actions, err.write_end(), STDERR_FILENO));
        /* The parent's ends are CLOEXEC and close on exec; the child ends that were not dup'd to 0/1/2 are closed
           here so a low-numbered pipe never survives into the program. */
        for (const int fd :
             {in.read_end(), in.write_end(), out.read_end(), out.write_end(), err.read_end(), err.write_end()}) {
            if (fd > STDERR_FILENO) add(posix_spawn_file_actions_addclose(&actions, fd));
        }

        pid_t pid = 0;
        const int spawned =
            actions_ok ? posix_spawnp(&pid, args.front(), &actions, nullptr, args.data(), envp.data()) : -1;
        posix_spawn_file_actions_destroy(&actions);
        if (spawned != 0) return nullptr;

        const int stdin_fd = in.take_write();
        const int stdout_fd = out.take_read();
        const int stderr_fd = err.take_read();
        std::unique_ptr<PosixChild> child;
        try {
            child = std::make_unique<PosixChild>(pid, stdin_fd, stdout_fd, stderr_fd);
        } catch (...) {
            ::kill(pid, SIGKILL);
            int status = 0;
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            if (stdin_fd >= 0) ::close(stdin_fd);
            if (stdout_fd >= 0) ::close(stdout_fd);
            if (stderr_fd >= 0) ::close(stderr_fd);
            return nullptr;
        }
        try {
            child->start_drain();
        } catch (...) {
            /* The object's destructor terminates, reaps and closes what it owns. */
            return nullptr;
        }
        return child;
    } catch (...) {
        return nullptr;
    }
}

} // namespace aw::smlq_sfw::platform
