/** @file stdio_fake.hpp FakeChild, FakeFactory, ManualClock and StdioRig — the scripted child and collaborators the
    stdio transport's tests drive */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef MCP_TESTS_STDIO_FAKE_HPP
#define MCP_TESTS_STDIO_FAKE_HPP

/* Test support for the stdio transport. A FakeChild holds its stdout in a buffer the client's reader thread drains in
   chunks and hands each request line to a handler, so a whole MCP conversation is a function of what the client
   wrote; nothing in the domain layer spawns a real child. The clock does not move unless a test advances it, so the
   one-minute restart window is asserted without waiting. */

#include "mcp_fake.hpp"

#include "mcp/mcp_client.hpp"
#include "platform/child_process.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::infra::mcp::testing {

using Output = std::vector<std::string>;

/* The JSON-RPC answers of a small well-behaved server: initialize, tools/list with one `run` tool and tools/call
   with the text "ok". A notification has no id and no answer. */
[[nodiscard]] inline Output standard_answers(const nlohmann::json& request) {
    if (!request.is_object() || !request.contains("id")) return {};
    const auto method = request.value("method", "");
    nlohmann::json result;
    if (method == "initialize") {
        result = nlohmann::json{{"protocolVersion", "2025-06-18"},
                                {"capabilities", nlohmann::json::object()},
                                {"serverInfo", {{"name", "fake"}, {"version", "1"}}}};
    } else if (method == "tools/list") {
        result = nlohmann::json{
            {"tools", nlohmann::json::array({nlohmann::json{
                          {"name", "run"}, {"description", "runs"}, {"inputSchema", {{"type", "object"}}}}})}};
    } else if (method == "tools/call") {
        result = nlohmann::json{{"content", nlohmann::json::array({nlohmann::json{{"type", "text"}, {"text", "ok"}}})}};
    } else {
        result = nlohmann::json::object();
    }
    return {nlohmann::json{{"jsonrpc", "2.0"}, {"id", request.at("id")}, {"result", std::move(result)}}.dump() + "\n"};
}

/* A clock a test drives explicitly. */
class ManualClock {
public:
    [[nodiscard]] std::chrono::steady_clock::time_point operator()() const {
        std::scoped_lock lock(mutex_);
        return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds{now_};
    }
    void advance(std::chrono::milliseconds delta) {
        std::scoped_lock lock(mutex_);
        now_ += delta.count();
    }

private:
    mutable std::mutex mutex_;
    std::int64_t now_ = 0;
};

/* The scripted child: the client's writes are recorded and each complete request line goes to the handler, whose
   output bytes are the child's stdout. The reader drains at most `chunk_limit` bytes per read, so a response can be
   split mid-line. */
class FakeChild final : public platform::ChildProcess {
public:
    using Handler = std::function<Output(std::string_view request_line)>;

    void set_handler(Handler handler) {
        std::scoped_lock lock(mutex_);
        handler_ = std::move(handler);
    }
    void keep_responses_in_chunks(std::size_t limit) {
        std::scoped_lock lock(mutex_);
        chunk_limit_ = limit;
    }
    void push_stdout(std::string bytes) {
        {
            std::scoped_lock lock(mutex_);
            stdout_.append(bytes);
        }
        cv_.notify_all();
    }
    /* Blocks until the client's reader has taken every byte pushed so far, or `timeout` passed. That is all it
       observes: the lines are out of the child's buffer, not yet dealt with by the transport, so a test cannot say
       which of its checks meets them. */
    [[nodiscard]] bool wait_stdout_taken(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [this] { return stdout_.empty(); });
    }
    void close_stdout() {
        {
            std::scoped_lock lock(mutex_);
            stdout_closed_ = true;
        }
        cv_.notify_all();
    }
    void set_stderr_bytes(std::uint64_t count) {
        std::scoped_lock lock(mutex_);
        stderr_bytes_ = count;
    }

    std::expected<void, std::error_code> write(std::string_view bytes,
                                               std::chrono::steady_clock::time_point deadline) override {
        std::vector<std::string> lines;
        Handler handler;
        {
            std::scoped_lock lock(mutex_);
            if (terminated_) return std::unexpected(std::make_error_code(std::errc::broken_pipe));
            if (std::chrono::steady_clock::now() >= deadline) {
                return std::unexpected(std::make_error_code(std::errc::timed_out));
            }
            input_.append(bytes);
            while (true) {
                const auto newline = input_.find('\n');
                if (newline == std::string::npos) break;
                lines.push_back(input_.substr(0, newline));
                input_.erase(0, newline + 1U);
                written_.push_back(lines.back());
            }
            handler = handler_;
        }
        for (const auto& line : lines) {
            if (!handler) continue;
            auto output = handler(line);
            std::scoped_lock lock(mutex_);
            for (auto& piece : output)
                stdout_.append(piece);
            cv_.notify_all();
        }
        return {};
    }

    std::expected<std::size_t, std::error_code> read(std::string& out, std::size_t max_bytes,
                                                     std::chrono::steady_clock::time_point deadline) override {
        std::unique_lock lock(mutex_);
        const bool ready =
            cv_.wait_until(lock, deadline, [this] { return !stdout_.empty() || stdout_closed_ || terminated_; });
        if (!ready) return std::unexpected(std::make_error_code(std::errc::timed_out));
        if (stdout_.empty()) return 0;
        const auto take = std::min({max_bytes, chunk_limit_, stdout_.size()});
        out.append(stdout_, 0, take);
        stdout_.erase(0, take);
        lock.unlock();
        cv_.notify_all();
        return take;
    }

    bool terminate(std::chrono::milliseconds grace) override {
        {
            std::scoped_lock lock(mutex_);
            ++terminate_calls_;
            last_grace_ = grace;
            terminated_ = true;
            exited_ = true;
        }
        cv_.notify_all();
        return true;
    }

    bool wait(std::chrono::milliseconds /*timeout*/) override {
        std::scoped_lock lock(mutex_);
        return exited_;
    }

    [[nodiscard]] std::uint64_t stderr_bytes() const override {
        std::scoped_lock lock(mutex_);
        return stderr_bytes_;
    }

    [[nodiscard]] std::vector<std::string> written() const {
        std::scoped_lock lock(mutex_);
        return written_;
    }
    [[nodiscard]] int terminate_calls() const {
        std::scoped_lock lock(mutex_);
        return terminate_calls_;
    }
    [[nodiscard]] std::chrono::milliseconds last_grace() const {
        std::scoped_lock lock(mutex_);
        return last_grace_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    Handler handler_;
    std::string input_;
    std::string stdout_;
    std::vector<std::string> written_;
    bool stdout_closed_ = false;
    bool terminated_ = false;
    bool exited_ = false;
    std::size_t chunk_limit_ = 4096;
    int terminate_calls_ = 0;
    std::chrono::milliseconds last_grace_{0};
    std::uint64_t stderr_bytes_ = 0;
};

/* The adapter that keeps the FakeChild inspectable after the transport destroys the process it owns. */
class SharedFakeChild final : public platform::ChildProcess {
public:
    explicit SharedFakeChild(std::shared_ptr<FakeChild> child)
        : child_(std::move(child)) {}

    std::expected<void, std::error_code> write(std::string_view bytes,
                                               std::chrono::steady_clock::time_point deadline) override {
        return child_->write(bytes, deadline);
    }
    std::expected<std::size_t, std::error_code> read(std::string& out, std::size_t max_bytes,
                                                     std::chrono::steady_clock::time_point deadline) override {
        return child_->read(out, max_bytes, deadline);
    }
    bool terminate(std::chrono::milliseconds grace) override { return child_->terminate(grace); }
    bool wait(std::chrono::milliseconds timeout) override { return child_->wait(timeout); }
    [[nodiscard]] std::uint64_t stderr_bytes() const override { return child_->stderr_bytes(); }

private:
    std::shared_ptr<FakeChild> child_;
};

/* One spawn per request the transport makes: it records the argument vector and environment it was handed and
   returns a fresh scripted child, or nullptr while `fail_next_spawn` stands. */
class FakeFactory final {
public:
    using Setup = std::function<void(FakeChild& child)>;

    std::unique_ptr<platform::ChildProcess> operator()(std::vector<std::string> argv,
                                                       std::map<std::string, std::string> env) {
        std::scoped_lock lock(mutex_);
        ++spawns_;
        if (fail_spawns_ > 0) {
            --fail_spawns_;
            return nullptr;
        }
        children_.push_back(std::make_shared<FakeChild>());
        argvs_.push_back(std::move(argv));
        envs_.push_back(std::move(env));
        if (setup_) setup_(*children_.back());
        return std::make_unique<SharedFakeChild>(children_.back());
    }

    void fail_next_spawn() {
        std::scoped_lock lock(mutex_);
        ++fail_spawns_;
    }
    void set_setup(Setup setup) {
        std::scoped_lock lock(mutex_);
        setup_ = std::move(setup);
    }
    [[nodiscard]] std::size_t spawns() const {
        std::scoped_lock lock(mutex_);
        return spawns_;
    }
    [[nodiscard]] std::shared_ptr<FakeChild> child(std::size_t index) const {
        std::scoped_lock lock(mutex_);
        return children_.at(index);
    }
    [[nodiscard]] std::vector<std::string> argv(std::size_t index) const {
        std::scoped_lock lock(mutex_);
        return argvs_.at(index);
    }
    [[nodiscard]] std::map<std::string, std::string> env(std::size_t index) const {
        std::scoped_lock lock(mutex_);
        return envs_.at(index);
    }

private:
    mutable std::mutex mutex_;
    std::size_t spawns_ = 0;
    int fail_spawns_ = 0;
    std::vector<std::shared_ptr<FakeChild>> children_;
    std::vector<std::vector<std::string>> argvs_;
    std::vector<std::map<std::string, std::string>> envs_;
    Setup setup_;
};

/* One stdio server as the tests configure it: a command, two arguments, one secret env value and the two default
   timeouts. */
[[nodiscard]] inline core::McpServerConfig stdio_server(std::string name = "local") {
    core::McpServerConfig server;
    server.name = std::move(name);
    server.transport = core::McpTransport::stdio;
    server.command = "fake-server";
    server.args = {"--flag", "two words"};
    server.env.emplace("TOKEN", "env-secret");
    server.connect_timeout = std::chrono::milliseconds{2000};
    server.call_timeout = std::chrono::milliseconds{10000};
    return server;
}

/* The client over the scripted factory; the telemetry recorder, the clock and the factory outlive it. */
struct StdioRig final {
    std::shared_ptr<Recorder> telemetry = std::make_shared<Recorder>();
    std::shared_ptr<ManualClock> clock = std::make_shared<ManualClock>();
    FakeFactory factory;
    McpClientOptions options;
    std::shared_ptr<McpClient> client;

    /* Several servers in their configuration order: each one's child is spawned on that server's first request, so a
       test tells the children apart by spawn order. */
    explicit StdioRig(std::vector<core::McpServerConfig> servers, bool enabled,
                      std::chrono::milliseconds list_timeout) {
        options.servers = std::move(servers);
        options.enabled = enabled;
        options.list_timeout = list_timeout;
        options.max_body_bytes = 4096;
        options.child_factory = [this](std::vector<std::string> argv, std::map<std::string, std::string> env) {
            return factory(std::move(argv), std::move(env));
        };
        client = std::make_shared<McpClient>(nullptr, options, telemetry, [clock = clock] { return (*clock)(); });
    }

    explicit StdioRig(core::McpServerConfig server = stdio_server(), bool enabled = true,
                      std::chrono::milliseconds list_timeout = std::chrono::milliseconds{5000})
        : StdioRig(std::vector<core::McpServerConfig>{std::move(server)}, enabled, list_timeout) {}

    [[nodiscard]] std::expected<std::vector<core::McpToolSpec>, core::Error> list(std::string name = "local") const {
        return client->list_tools(std::move(name)).result();
    }

    [[nodiscard]] std::expected<core::McpToolResult, core::Error>
    call(std::string server_name = "local", std::string tool = "run", std::string arguments = "{}") const {
        return client->call_tool(std::move(server_name), std::move(tool), std::move(arguments)).result();
    }
};

} // namespace aw::smlq_sfw::infra::mcp::testing

#endif // MCP_TESTS_STDIO_FAKE_HPP
