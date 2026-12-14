/** @file stdio_transport.cpp StdioTransport — newline-delimited JSON-RPC over a child's pipes: the reader thread that
    frames one line at a time, the writer under a mutex, the restart window and the shutdown that reaps the child */

#include "stdio/stdio_transport.hpp"

#include "json_rpc/codec.hpp"

#include "platform/child_process.hpp"
#include "platform/secret_string.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::mcp {

namespace {

constexpr auto kReadSlice = std::chrono::milliseconds{50};
constexpr auto kRestartWindow = std::chrono::minutes{1};
/* The bound the shutdown holds every child to: SIGTERM, this long, then SIGKILL. */
constexpr auto kTerminateGrace = std::chrono::milliseconds{2000};
constexpr std::size_t kReadBuffer = 4096;

[[nodiscard]] core::Error unavailable(std::string message) {
    return core::Error{core::ErrorCode::mcp_unavailable, std::move(message)};
}

[[nodiscard]] core::Error protocol(std::string message) {
    return core::Error{core::ErrorCode::mcp_protocol_error, std::move(message)};
}

[[nodiscard]] core::Error timed_out() {
    return core::Error{core::ErrorCode::mcp_timeout, "the server did not answer before the deadline"};
}

/* The numeric id of a JSON-RPC response, or nullopt when the line is not a response or its id is not a number. */
[[nodiscard]] std::optional<std::int64_t> response_id(const nlohmann::json& doc) {
    const auto id = doc.find("id");
    if (id == doc.end()) return std::nullopt;
    if (id->is_number_integer()) return id->get<std::int64_t>();
    if (id->is_number_unsigned()) {
        const auto value = id->get<std::uint64_t>();
        if (value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return static_cast<std::int64_t>(value);
        }
    }
    return std::nullopt;
}

} // namespace

struct StdioTransport::Impl {
    struct Pending {
        bool active = false;
        std::int64_t id = 0;
        bool answered = false;
        std::string line;
        std::optional<core::Error> error;
    };

    Impl(core::McpServerConfig server_in, ChildFactory factory_in, std::chrono::milliseconds list_timeout_in,
         std::size_t max_body_bytes_in, McpClient::steady_clock_fn clock_in)
        : server(std::move(server_in)),
          factory(std::move(factory_in)),
          list_timeout(list_timeout_in),
          max_body_bytes(max_body_bytes_in),
          clock(std::move(clock_in)) {}

    core::McpServerConfig server;
    ChildFactory factory;
    std::chrono::milliseconds list_timeout;
    std::size_t max_body_bytes;
    McpClient::steady_clock_fn clock;

    mutable std::mutex mutex;
    std::mutex write_mutex;
    std::condition_variable answered_cv;
    std::unique_ptr<platform::ChildProcess> child;
    std::thread reader;
    bool stopping = false;
    bool alive = false;
    bool has_started = false;
    std::chrono::steady_clock::time_point last_start;
    Pending pending;
    std::unordered_set<std::int64_t> abandoned;

    /* Reports `error` to the one request waiting for an answer, if any. */
    void fail_pending(core::Error error) {
        {
            std::scoped_lock lock(mutex);
            if (!pending.active || pending.answered) return;
            pending.error = std::move(error);
            pending.answered = true;
        }
        answered_cv.notify_all();
    }

    /* One complete line from the child: a response answers the waiting request; a notification or a server request is
       ignored; a line that is not a JSON object is a protocol failure for the request that waits. */
    void deliver_line(std::string_view line) {
        if (line.empty()) return;
        auto doc = nlohmann::json::parse(line, nullptr, /*allow_exceptions=*/false);
        if (doc.is_discarded()) {
            fail_pending(protocol("the answer is not JSON"));
            return;
        }
        if (!doc.is_object()) {
            fail_pending(protocol("the answer is not a JSON object"));
            return;
        }
        /* A message with a method is a notification or a request the server sends; this client answers neither. */
        if (doc.contains("method")) return;
        if (!doc.contains("id")) return;
        const auto id = response_id(doc);
        {
            std::scoped_lock lock(mutex);
            if (!pending.active || pending.answered) return;
            if (id.has_value() && *id != pending.id) {
                /* The late answer to a request that already timed out belongs to nobody. */
                if (const auto stale = abandoned.find(*id); stale != abandoned.end()) {
                    abandoned.erase(stale);
                    return;
                }
            }
            pending.line = std::string{line};
            pending.answered = true;
        }
        answered_cv.notify_all();
    }

    /* The reader thread: frames newline-delimited lines and reports a child that ended or could not be read. */
    void read_loop(platform::ChildProcess* proc) {
        std::string buffer;
        while (true) {
            {
                std::scoped_lock lock(mutex);
                if (stopping) return;
            }
            std::string chunk;
            const auto deadline = std::chrono::steady_clock::now() + kReadSlice;
            auto got = proc->read(chunk, kReadBuffer, deadline);
            if (!got) {
                if (got.error() == std::errc::timed_out) continue;
                mark_dead("the server's process could not be read");
                return;
            }
            if (*got == 0) {
                mark_dead("the server's process ended before it answered");
                return;
            }
            buffer.append(chunk);
            while (true) {
                const auto newline = buffer.find('\n');
                if (newline == std::string::npos) break;
                std::string line = buffer.substr(0, newline);
                buffer.erase(0, newline + 1U);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                deliver_line(line);
            }
            if (buffer.size() > max_body_bytes) {
                /* One line past the ceiling is refused whole and the buffer dropped, so a broken server cannot grow
                   the reader without bound. */
                buffer.clear();
                fail_pending(protocol("an answer line is longer than the ceiling"));
            }
        }
    }

    /* The child ended or closed its stdout: it is not alive until the restart window allows a new one, and the
       request waiting for it answers `mcp_unavailable`. */
    void mark_dead(std::string message) {
        {
            std::scoped_lock lock(mutex);
            alive = false;
        }
        fail_pending(unavailable(std::move(message)));
        answered_cv.notify_all();
    }

    /* Starts a child when none is alive and the restart window allows it; null when the launch failed or the window
       has not passed. Called from the client's worker only. */
    platform::ChildProcess* ensure_child() {
        std::unique_ptr<platform::ChildProcess> previous;
        std::thread previous_reader;
        {
            std::scoped_lock lock(mutex);
            if (stopping) return nullptr;
            if (child != nullptr && alive) return child.get();
            if (has_started) {
                const auto now = clock();
                if (now - last_start < kRestartWindow) return nullptr;
            }
            has_started = true;
            last_start = clock();
            previous = std::move(child);
            previous_reader = std::move(reader);
            alive = false;
        }
        if (previous != nullptr) static_cast<void>(previous->terminate(std::chrono::milliseconds{0}));
        if (previous_reader.joinable()) previous_reader.join();
        previous.reset();

        std::vector<std::string> argv;
        argv.reserve(server.args.size() + 1U);
        argv.push_back(server.command);
        argv.insert(argv.end(), server.args.begin(), server.args.end());
        auto spawned =
            factory ? factory(std::move(argv), server.env) : platform::spawn_process(std::move(argv), server.env);
        if (spawned == nullptr) return nullptr;
        {
            std::scoped_lock lock(mutex);
            if (stopping) return nullptr;
            child = std::move(spawned);
            alive = true;
            try {
                reader = std::thread([this, proc = child.get()] { read_loop(proc); });
            } catch (...) {
                child.reset();
                alive = false;
                return nullptr;
            }
            return child.get();
        }
    }

    std::expected<void, core::Error> write_line(std::string_view line, std::chrono::milliseconds timeout) {
        std::scoped_lock lock(write_mutex);
        platform::ChildProcess* proc = nullptr;
        {
            std::scoped_lock state_lock(mutex);
            if (child != nullptr) proc = child.get();
        }
        if (proc == nullptr) return std::unexpected(unavailable("the server's process could not be started"));
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        auto written = proc->write(line, deadline);
        if (written) return {};
        if (written.error() == std::errc::timed_out) return std::unexpected(timed_out());
        return std::unexpected(unavailable("the server's process ended before the request was written"));
    }

    std::expected<nlohmann::json, core::Error>
    request(std::int64_t id, std::string_view method, const nlohmann::json& params, std::chrono::milliseconds timeout) {
        if (ensure_child() == nullptr) {
            return std::unexpected(unavailable("the server's process could not be started"));
        }
        {
            std::scoped_lock lock(mutex);
            if (pending.active) {
                return std::unexpected(unavailable("another request is already waiting for this server"));
            }
            pending = Pending{};
            pending.active = true;
            pending.id = id;
        }
        std::string line = request_message(id, method, params);
        line.push_back('\n');
        auto written = write_line(line, timeout);
        if (!written) {
            std::scoped_lock lock(mutex);
            if (pending.id == id) pending = Pending{};
            return std::unexpected(written.error());
        }
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock lock(mutex);
        const bool answered = answered_cv.wait_until(lock, deadline, [this] { return pending.answered || stopping; });
        Pending done = std::move(pending);
        pending = Pending{};
        const bool was_stopping = stopping;
        lock.unlock();
        if (was_stopping && !answered) {
            return std::unexpected(unavailable("the MCP client is stopping"));
        }
        if (!answered) {
            abandoned.insert(id);
            return std::unexpected(timed_out());
        }
        if (done.error.has_value()) return std::unexpected(std::move(*done.error));
        return parse_json_result(done.line, id);
    }
};

StdioTransport::StdioTransport(core::McpServerConfig server, ChildFactory factory,
                               std::chrono::milliseconds list_timeout, std::size_t max_body_bytes,
                               McpClient::steady_clock_fn clock)
    : impl_(std::make_unique<Impl>(std::move(server), std::move(factory), list_timeout, max_body_bytes,
                                   std::move(clock))) {}

StdioTransport::~StdioTransport() {
    try {
        stop();
    } catch (...) {
        /* A destructor must not throw: the transport's own stop is bounded and idempotent, and the only value it
           builds is a fixed error message. */
        (void)0;
    }
}

std::expected<nlohmann::json, core::Error> StdioTransport::request(std::int64_t id, std::string_view method,
                                                                   const nlohmann::json& params,
                                                                   std::chrono::milliseconds timeout) {
    return impl_->request(id, method, params, timeout);
}

std::expected<void, core::Error> StdioTransport::notify(std::string_view method, std::chrono::milliseconds timeout) {
    if (impl_->ensure_child() == nullptr) {
        return std::unexpected(unavailable("the server's process could not be started"));
    }
    std::string line = notification_message(method);
    line.push_back('\n');
    return impl_->write_line(line, timeout);
}

void StdioTransport::stop() {
    {
        std::scoped_lock lock(impl_->mutex);
        if (impl_->stopping) return;
        impl_->stopping = true;
    }
    impl_->answered_cv.notify_all();
    std::unique_ptr<platform::ChildProcess> proc;
    std::thread reader_to_join;
    {
        std::scoped_lock lock(impl_->mutex);
        proc = std::move(impl_->child);
        reader_to_join = std::move(impl_->reader);
    }
    if (proc != nullptr) static_cast<void>(proc->terminate(kTerminateGrace));
    if (reader_to_join.joinable()) reader_to_join.join();
    /* The transport's own copy of the environment and header values is a secret; it is wiped before stop returns. */
    for (auto& [name, value] : impl_->server.env)
        platform::wipe_string(value);
    for (auto& [name, value] : impl_->server.headers)
        platform::wipe_string(value);
}

} // namespace aw::smlq_sfw::infra::mcp
