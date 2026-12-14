/** @file child_process.hpp ChildProcess and spawn_process — one long-lived child whose stdin and stdout are pipes:
    argv only, never a shell, the configured environment plus PATH */

#ifndef PLATFORM_CHILD_PROCESS_HPP
#define PLATFORM_CHILD_PROCESS_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace aw::smlq_sfw::platform {

/* One child process this process started, with pipes on its stdin and stdout and its stderr drained on a thread of its
   own so a chatty program can never block on a full pipe. The stderr bytes are counted and never stored or logged.
   No method is safe to call concurrently with another on the same object except `terminate` and `wait` against a
   reader, which the MCP client does at shutdown. */
class ChildProcess {
public:
    virtual ~ChildProcess() = default;
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    /* Writes all of `bytes` to the child's stdin before `deadline`; a deadline that passes, a child that closed its
       stdin or any other write failure is an error. */
    [[nodiscard]] virtual std::expected<void, std::error_code>
    write(std::string_view bytes, std::chrono::steady_clock::time_point deadline) = 0;

    /* Appends what the child wrote to its stdout to `out` — at most `max_bytes` — and returns the count. 0 means the
       child closed its stdout or exited; a deadline that passes with nothing to read is `std::errc::timed_out`. The
       call never waits past `deadline`. */
    [[nodiscard]] virtual std::expected<std::size_t, std::error_code>
    read(std::string& out, std::size_t max_bytes, std::chrono::steady_clock::time_point deadline) = 0;

    /* Closes the child's stdin, asks it to exit, waits up to `grace` for it, then kills it and reaps it; true when it
       was reaped. Idempotent. */
    [[nodiscard]] virtual bool terminate(std::chrono::milliseconds grace) = 0;

    /* Waits up to `timeout` for the child to exit, reaping it; true when it was reaped — now or on an earlier call. */
    [[nodiscard]] virtual bool wait(std::chrono::milliseconds timeout) = 0;

    /* The bytes the child's stderr has carried so far; the content is discarded, never returned or logged. */
    [[nodiscard]] virtual std::uint64_t stderr_bytes() const = 0;

protected:
    ChildProcess() = default;
};

/* Starts `argv[0]` with the rest as its argument vector, resolving the program through PATH and never through a
   shell. The child's environment is `env` plus this process's PATH and nothing else from the parent. nullptr when the
   program could not be started or `argv` is empty. The child has pipes on stdin and stdout and its stderr is drained;
   the caller owns it and must terminate or wait it — the destructor kills and reaps a child still running. */
[[nodiscard]] std::unique_ptr<ChildProcess> spawn_process(std::vector<std::string> argv,
                                                          const std::map<std::string, std::string>& env);

} // namespace aw::smlq_sfw::platform

#endif // PLATFORM_CHILD_PROCESS_HPP
