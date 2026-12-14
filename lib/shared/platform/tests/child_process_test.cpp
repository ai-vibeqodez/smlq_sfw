/** @file child_process_test.cpp The POSIX half of ChildProcess against real children: the pipe round trip, argv and
    the minimal environment, the read deadline, the SIGPIPE-safe write, the stderr drain and the terminate/reap */

#include "platform/child_process.hpp"
#include "platform/env.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace plat = aw::smlq_sfw::platform;

namespace {

/* Reads from `child` until the accumulated text holds `needle` or the child closes its stdout, failing the case if
   either the read or the deadline does. */
std::string read_until(plat::ChildProcess& child, std::string_view needle,
                       std::chrono::steady_clock::time_point deadline) {
    std::string seen;
    while (!seen.contains(needle)) {
        const auto got = child.read(seen, 4096, deadline);
        if (!got) {
            INFO("read failed: " << got.error().message());
            REQUIRE(got);
        }
        if (*got == 0) break;
    }
    return seen;
}

std::string read_to_end(plat::ChildProcess& child, std::chrono::steady_clock::time_point deadline) {
    std::string seen;
    while (true) {
        const auto got = child.read(seen, 4096, deadline);
        if (!got) {
            INFO("read failed: " << got.error().message());
            REQUIRE(got);
        }
        if (*got == 0) return seen;
    }
}

} // namespace

TEST_CASE("platform: spawn_process round-trips bytes through a child's pipes", "[platform][process]") {
    auto child = plat::spawn_process({"cat"}, {});
    REQUIRE(child);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    REQUIRE(child->write("hello\n", deadline));
    REQUIRE(read_until(*child, "hello\n", deadline) == "hello\n");
    REQUIRE(child->terminate(std::chrono::milliseconds{1000}));
    /* terminate reaped it, so a later wait answers at once. */
    REQUIRE(child->wait(std::chrono::milliseconds{0}));
}

TEST_CASE("platform: spawn_process resolves through PATH and rejects what it cannot start", "[platform][process]") {
    REQUIRE(plat::spawn_process({}, {}) == nullptr);
    REQUIRE(plat::spawn_process({"smlq_sfw_no_such_program_9f3a"}, {}) == nullptr);
    /* A bare name is resolved through the parent's PATH, never through a shell. */
    auto child = plat::spawn_process({"true"}, {});
    REQUIRE(child);
    REQUIRE(child->wait(std::chrono::seconds{5}));
}

TEST_CASE("platform: spawn_process passes argv verbatim and only the configured environment plus PATH",
          "[platform][process]") {
    REQUIRE(plat::set_env("SMLQ_PARENT_ONLY_9F3A", "parent-value"));
    const auto parent_path = plat::get_env("PATH").value_or(std::string{});
    REQUIRE_FALSE(parent_path.empty());

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    auto child = plat::spawn_process({"sh", "-c",
                                      R"(printf '%s|%s|%s|%s' "$1" "$TOKEN" "$PATH" "${SMLQ_PARENT_ONLY_9F3A-unset}")",
                                      "sh", "two words"},
                                     {{"TOKEN", "configured"}, {"PATH", "/custom/bin"}});
    REQUIRE(child);
    REQUIRE(read_to_end(*child, deadline) == "two words|configured|/custom/bin|unset");
    REQUIRE(child->terminate(std::chrono::milliseconds{1000}));

    /* A configured env without PATH still gets the parent's PATH and nothing else from the parent. */
    auto inherited = plat::spawn_process({"sh", "-c", R"(printf '%s|%s' "$PATH" "${SMLQ_PARENT_ONLY_9F3A-unset}")"},
                                         {{"TOKEN", "configured"}});
    REQUIRE(inherited);
    REQUIRE(read_to_end(*inherited, deadline) == parent_path + "|unset");
    REQUIRE(inherited->terminate(std::chrono::milliseconds{1000}));
    REQUIRE(plat::unset_env("SMLQ_PARENT_ONLY_9F3A"));
}

TEST_CASE("platform: a ChildProcess read that waits past its deadline times out and reads on afterwards",
          "[platform][process]") {
    auto child = plat::spawn_process({"cat"}, {});
    REQUIRE(child);
    std::string out;
    const auto timed = child->read(out, 16, std::chrono::steady_clock::now() + std::chrono::milliseconds{50});
    REQUIRE_FALSE(timed);
    REQUIRE(timed.error() == std::errc::timed_out);
    REQUIRE(out.empty());

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    REQUIRE(child->write("later\n", deadline));
    REQUIRE(read_until(*child, "later\n", deadline) == "later\n");
    REQUIRE(child->terminate(std::chrono::milliseconds{1000}));
}

TEST_CASE("platform: a ChildProcess write after the child exited is an error, never SIGPIPE", "[platform][process]") {
    auto child = plat::spawn_process({"sh", "-c", "exit 0"}, {});
    REQUIRE(child);
    REQUIRE(child->wait(std::chrono::seconds{5}));
    const auto wrote = child->write("x", std::chrono::steady_clock::now() + std::chrono::seconds{1});
    REQUIRE_FALSE(wrote);
    REQUIRE(wrote.error() == std::errc::broken_pipe);
}

TEST_CASE("platform: the child's stderr is drained and counted, never kept", "[platform][process]") {
    auto child = plat::spawn_process({"sh", "-c", "printf 'err-bytes' >&2; printf 'out'"}, {});
    REQUIRE(child);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    REQUIRE(read_to_end(*child, deadline) == "out");
    /* The drain thread may finish a moment after the child's stdout closed. */
    const auto stderr_deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (child->stderr_bytes() < 9 && std::chrono::steady_clock::now() < stderr_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(child->stderr_bytes() == 9);
    REQUIRE(child->terminate(std::chrono::milliseconds{1000}));
}

TEST_CASE("platform: terminate kills a child that ignores the signal and reaps it", "[platform][process]") {
    auto child = plat::spawn_process({"sh", "-c", "trap '' TERM; printf ready; exec sleep 5"}, {});
    REQUIRE(child);
    /* Wait until the trap is in place: a signal sent before the shell ran its first command would be the default
       action, not the ignored one this case is about. */
    REQUIRE(read_until(*child, "ready", std::chrono::steady_clock::now() + std::chrono::seconds{5}) == "ready");
    const auto started = std::chrono::steady_clock::now();
    REQUIRE(child->terminate(std::chrono::milliseconds{100}));
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    REQUIRE(elapsed >= 100);
    REQUIRE(elapsed < 5000);
    REQUIRE(child->wait(std::chrono::milliseconds{0}));
}
