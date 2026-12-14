/** @file mcp_fake.hpp ScriptedTransport, StepClock, Recorder, LogCapture and Rig — the collaborators the MCP client's
    tests script */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef MCP_TESTS_MCP_FAKE_HPP
#define MCP_TESTS_MCP_FAKE_HPP

/* Test support for infra/mcp. The transport is scripted: every POST pops the next answer of one list, so a server's
   conversation — initialize, initialized, list, call — is a list and not a socket. The clock moves only when it is
   asked the time, so a latency is non-zero without sleeping. */

#include "mcp/mcp_client.hpp"

#include "core/mcp/mcp.hpp"
#include "core/trace_id.hpp"
#include "http/http_transport.hpp"

#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::mcp::testing {

namespace http = aw::smlq_sfw::infra::http;

using Answer = std::expected<http::HttpResponse, core::Error>;

/* A JSON-RPC result answered as an application/json body for the request `id`. */
[[nodiscard]] inline http::HttpResponse json_answer(std::int64_t id, nlohmann::json result) {
    return http::HttpResponse{200,
                              nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}.dump(),
                              {},
                              "application/json"};
}

/* The 202 an initialized notification is answered with: no body, no media type. */
[[nodiscard]] inline http::HttpResponse accepted() {
    return http::HttpResponse{202, {}, {}, {}};
}

/* One server as the tests configure it: an endpoint, one secret header and the two default timeouts. */
[[nodiscard]] inline core::McpServerConfig server_config(std::string name = "alpha") {
    core::McpServerConfig server;
    server.name = std::move(name);
    server.endpoint = "https://mcp.example.com/mcp";
    server.headers.emplace("Authorization", "Bearer secret-token-9f3a");
    server.connect_timeout = std::chrono::milliseconds{2000};
    server.call_timeout = std::chrono::milliseconds{10000};
    return server;
}

/* Every POST answered from a script, every request recorded. */
class ScriptedTransport final : public http::IHttpTransport {
public:
    struct Call {
        std::string url;
        std::string body;
        std::vector<std::string> headers;
        std::string content_type;
        std::chrono::milliseconds connect_timeout{0};
        std::chrono::milliseconds total_timeout{0};
        std::size_t max_body_bytes = 0;
    };

    std::expected<http::HttpResponse, core::Error> post(http::HttpRequest request) override {
        std::scoped_lock lock(mutex_);
        calls_.push_back(Call{request.url, request.body, request.headers, request.content_type, request.connect_timeout,
                              request.total_timeout, request.max_body_bytes});
        if (script_.empty()) {
            return std::unexpected(
                core::Error{core::ErrorCode::http_unavailable, "no scripted answer", std::move(request.trace_id)});
        }
        Answer answer = std::move(script_.front());
        script_.pop_front();
        return answer;
    }

    std::expected<http::HttpResponse, core::Error> get(http::HttpRequest request) override {
        return std::unexpected(
            core::Error{core::ErrorCode::http_unavailable, "the MCP client never GETs", std::move(request.trace_id)});
    }

    /* One more answer, for the next POST. */
    void answer(Answer answer) {
        std::scoped_lock lock(mutex_);
        script_.push_back(std::move(answer));
    }

    [[nodiscard]] std::vector<Call> calls() const {
        std::scoped_lock lock(mutex_);
        return calls_;
    }

private:
    mutable std::mutex mutex_;
    std::deque<Answer> script_;
    std::vector<Call> calls_;
};

/* A clock that moves only when it is asked the time: each read advances by its step. */
class StepClock final {
public:
    explicit StepClock(std::chrono::milliseconds step)
        : step_(step.count()) {}

    std::chrono::steady_clock::time_point operator()() {
        const auto now = now_.fetch_add(step_);
        return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds{now};
    }

private:
    std::atomic<std::int64_t> now_{0};
    std::int64_t step_;
};

/* What the client reports, recorded: the server counts, the call outcomes and every call latency. Read once the task
   has answered: nothing guards the vectors. */
struct Recorder final : core::ITelemetry {
    struct ServerCount {
        core::McpTransport transport;
        core::McpServerState state;
        std::size_t count;
    };

    std::vector<ServerCount> server_counts;
    std::vector<core::McpCallStatus> call_statuses;
    std::vector<double> call_seconds;

    void set_mcp_servers(core::McpTransport transport, core::McpServerState state, std::size_t count) override {
        server_counts.push_back(ServerCount{transport, state, count});
    }
    void mcp_tool_call(core::McpCallStatus status) override { call_statuses.push_back(status); }
    void observe_mcp_tool_latency(std::chrono::duration<double> elapsed) override {
        call_seconds.push_back(elapsed.count());
    }

    /* The last reported count for one transport and state, or 0 when the client never reported it. */
    [[nodiscard]] std::size_t count(core::McpTransport transport, core::McpServerState state) const {
        std::size_t found = 0;
        for (const auto& entry : server_counts) {
            if (entry.transport == transport && entry.state == state) found = entry.count;
        }
        return found;
    }
};

class LogCapture final {
public:
    LogCapture()
        : sink_(std::make_shared<Sink>()),
          previous_(spdlog::default_logger()) {
        auto logger = std::make_shared<spdlog::logger>("capture", sink_);
        logger->set_level(spdlog::level::trace);
        spdlog::set_default_logger(std::move(logger));
    }
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;
    ~LogCapture() { spdlog::set_default_logger(previous_); }

    [[nodiscard]] std::vector<std::string> lines() { return sink_->lines(); }

    /* The first line at `level` that contains `what`, or empty: a Warn is asserted as a Warn, not merely as some
       line. */
    [[nodiscard]] std::string line_containing(spdlog::level::level_enum level, std::string_view what) {
        for (const auto& line : sink_->lines()) {
            if (line.contains(what) && line.starts_with(fmt::format("[{}] ", spdlog::level::to_string_view(level)))) {
                return line;
            }
        }
        return {};
    }

private:
    class Sink final : public spdlog::sinks::base_sink<std::mutex> {
    public:
        [[nodiscard]] std::vector<std::string> lines() {
            std::scoped_lock lock(mutex_);
            return lines_;
        }

    protected:
        void sink_it_(const spdlog::details::log_msg& msg) override {
            lines_.push_back(fmt::format("[{}] {}", spdlog::level::to_string_view(msg.level), msg.payload));
        }
        void flush_() override {}

    private:
        std::vector<std::string> lines_;
    };

    std::shared_ptr<Sink> sink_;
    std::shared_ptr<spdlog::logger> previous_;
};

/* The client over the scripted collaborators. The recorder and the transport outlive it. */
struct Rig final {
    std::shared_ptr<Recorder> telemetry = std::make_shared<Recorder>();
    std::shared_ptr<ScriptedTransport> transport = std::make_shared<ScriptedTransport>();
    std::shared_ptr<StepClock> clock = std::make_shared<StepClock>(std::chrono::milliseconds{250});
    McpClientOptions options;
    std::shared_ptr<McpClient> client;

    explicit Rig(std::vector<core::McpServerConfig> servers = {server_config()}, bool enabled = true) {
        options.servers = std::move(servers);
        options.enabled = enabled;
        options.list_timeout = std::chrono::milliseconds{5000};
        options.max_body_bytes = 4096;
        client = std::make_shared<McpClient>(transport, options, telemetry, [clock = clock] { return (*clock)(); });
    }

    [[nodiscard]] std::expected<std::vector<core::McpToolSpec>, core::Error> list(std::string server = "alpha") const {
        return client->list_tools(std::move(server)).result();
    }

    [[nodiscard]] std::expected<core::McpToolResult, core::Error>
    call(std::string server = "alpha", std::string tool = "run", std::string arguments = "{}") const {
        return client->call_tool(std::move(server), std::move(tool), std::move(arguments)).result();
    }
};

} // namespace aw::smlq_sfw::infra::mcp::testing

#endif // MCP_TESTS_MCP_FAKE_HPP
