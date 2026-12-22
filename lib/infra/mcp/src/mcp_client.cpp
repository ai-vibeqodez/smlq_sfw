/** @file mcp_client.cpp The client on its request threads, one per configured server: the initialize handshake once per
    server, tools/list with the revision it bumps, tools/call with the server's deadline, the state the telemetry gauge
    reads and one Warn naming a server that failed — never a header, an argument or a result */

#include "mcp/mcp_client.hpp"

#include "http/http_server_transport.hpp"
#include "json_rpc/codec.hpp"
#include "stdio/stdio_transport.hpp"
#include "transport.hpp"

#include "http/http_transport.hpp"
#include "http/http_worker.hpp"
#include "platform/secret_string.hpp"
#include "smlq_sfw/build_info.hpp"
#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::mcp {

namespace {

constexpr std::string_view kProtocolVersion = "2025-06-18";
constexpr std::string_view kClientName = "smlq_sfw";

/* A name a log line may carry: non-empty, and no control byte that could forge a second record. The server names come
   from validated configuration; a tool name is the caller's or the server's, so both are checked before either is
   logged. */
[[nodiscard]] bool loggable(std::string_view text) {
    return !text.empty() &&
           std::ranges::none_of(text, [](char c) { return std::iscntrl(static_cast<unsigned char>(c)) != 0; });
}

[[nodiscard]] std::string_view code_name(core::ErrorCode code) {
    return core::Error{code, ""}.code_name();
}

[[nodiscard]] bool same_tools(const std::vector<core::McpToolSpec>& left, const std::vector<core::McpToolSpec>& right) {
    return std::ranges::equal(left, right, [](const core::McpToolSpec& a, const core::McpToolSpec& b) {
        return a.name == b.name && a.description == b.description && a.input_schema_json == b.input_schema_json;
    });
}

} // namespace

struct McpClient::Impl {
    struct ServerState {
        core::McpServerState state = core::McpServerState::disabled;
        bool initialized = false;
        bool has_listed = false;
        std::uint64_t revision = 0;
        std::vector<core::McpToolSpec> tools;
    };

    Impl(std::shared_ptr<http::IHttpTransport> transport_in, McpClientOptions options_in,
         std::shared_ptr<core::ITelemetry> telemetry_in, http::steady_clock_fn clock_in)
        : transport(std::move(transport_in)),
          options(std::move(options_in)),
          telemetry(std::move(telemetry_in)),
          clock(std::move(clock_in)),
          states(options.servers.size()) {
        /* One transport and one request thread per configured server: an HTTP exchange over the shared transport, or a
           child process of its own. Only an HTTP server needs the shared transport, so a stdio-only client may hold
           none. Each server's requests queue on its own thread, so a server that hangs holds up nobody else's. */
        transports.reserve(options.servers.size());
        workers.reserve(options.servers.size());
        for (const auto& server : options.servers) {
            if (server.transport == core::McpTransport::stdio) {
                transports.push_back(std::make_unique<StdioTransport>(
                    server, options.child_factory, options.list_timeout, options.max_body_bytes, clock));
            } else {
                transports.push_back(std::make_unique<HttpServerTransport>(server, *transport, options.max_body_bytes));
            }
            workers.push_back(std::make_unique<http::HttpWorker>(1));
        }
        /* An enabled server has not connected yet, which is `failed` until the first successful initialize; a
           disabled client's servers are `disabled` and nothing will ask them. */
        for (auto& state : states) {
            state.state = options.enabled ? core::McpServerState::failed : core::McpServerState::disabled;
        }
        report_states();
    }

    std::shared_ptr<http::IHttpTransport> transport;
    McpClientOptions options;
    std::shared_ptr<core::ITelemetry> telemetry;
    http::steady_clock_fn clock;
    mutable std::mutex mutex;
    /* Relaxed on purpose: an id is a number nothing else is ordered through, so the counter needs no edge with the
       state `mutex` guards. It is one counter for every request thread, so no two requests ever share an id. */
    std::atomic<std::int64_t> next_id{1};
    std::vector<ServerState> states;
    std::vector<std::unique_ptr<ServerTransport>> transports;
    /* Declared last: each one's destructor joins its thread, so a request still running finishes before anything it
       reads is destroyed. */
    std::vector<std::unique_ptr<http::HttpWorker>> workers;

    [[nodiscard]] std::int64_t take_id() { return next_id.fetch_add(1, std::memory_order::relaxed); }

    /* The thread a request to the server at `index` runs on: that server's own, so the request waits only behind the
       ones to the same server. */
    [[nodiscard]] http::HttpWorker& worker_for(std::size_t index) { return *workers.at(index); }

    /* What a list to the server named `name` is admitted to, answered before any request thread is asked: that
       server's index, or the refusal. A disabled client and a name no configuration carries touch no server, so
       nothing is posted for them, they wait behind nobody, and a client with no servers needs no thread to refuse. */
    [[nodiscard]] std::expected<std::size_t, core::Error> admit_list(const std::string& name) const {
        if (!options.enabled) {
            tel::Warn("mcp: server={} code={}: MCP is disabled", name, code_name(core::ErrorCode::mcp_unavailable));
            return std::unexpected(core::Error{core::ErrorCode::mcp_unavailable, "MCP is disabled"});
        }
        const auto index = find_server(name);
        if (!index) {
            tel::Warn("mcp: server={} code={}: no such configured server", name,
                      code_name(core::ErrorCode::mcp_unavailable));
            return std::unexpected(
                core::Error{core::ErrorCode::mcp_unavailable, "no configured MCP server has that name"});
        }
        return *index;
    }

    /* The same for a call, whose refusal also counts in the call metric. */
    [[nodiscard]] std::expected<std::size_t, core::Error> admit_call(const std::string& name,
                                                                     const std::string& tool) const {
        if (!options.enabled)
            return std::unexpected(refused(name, tool, core::ErrorCode::mcp_unavailable, "MCP is disabled"));
        const auto index = find_server(name);
        if (!index) {
            return std::unexpected(
                refused(name, tool, core::ErrorCode::mcp_unavailable, "no configured MCP server has that name"));
        }
        return *index;
    }

    /* The count of configured servers in one state per transport, reported after every change. Called with the
       mutex held (or from the constructor). */
    void report_states() {
        for (const auto transport_kind : {core::McpTransport::http, core::McpTransport::stdio}) {
            for (const auto state :
                 {core::McpServerState::connected, core::McpServerState::failed, core::McpServerState::disabled}) {
                std::size_t count = 0;
                for (std::size_t index = 0; index < states.size(); ++index) {
                    if (options.servers.at(index).transport == transport_kind && states.at(index).state == state) {
                        ++count;
                    }
                }
                telemetry->set_mcp_servers(transport_kind, state, count);
            }
        }
    }

    [[nodiscard]] std::optional<std::size_t> find_server(std::string_view name) const {
        for (std::size_t index = 0; index < options.servers.size(); ++index) {
            if (options.servers.at(index).name == name) return index;
        }
        return std::nullopt;
    }

    /* One initialize or list failure: the server is `failed` for the next list to retry, the gauge is updated, and
       one Warn names the server and `mcp_unavailable`; the answer to the caller is that same code. */
    core::Error list_failure(std::size_t index, const core::Error& cause) {
        {
            std::scoped_lock lock(mutex);
            states.at(index).state = core::McpServerState::failed;
            states.at(index).initialized = false;
            report_states();
        }
        tel::Warn("mcp: server={} code={}: {}", options.servers.at(index).name,
                  code_name(core::ErrorCode::mcp_unavailable), cause.message);
        return core::Error{core::ErrorCode::mcp_unavailable, cause.message};
    }

    /* The handshake once per server: initialize, then notifications/initialized. Idempotent once it succeeded. */
    [[nodiscard]] std::expected<void, core::Error> ensure_initialized(std::size_t index) {
        {
            std::scoped_lock lock(mutex);
            if (states.at(index).initialized) return {};
        }
        const auto params =
            nlohmann::json{{"protocolVersion", std::string{kProtocolVersion}},
                           {"capabilities", nlohmann::json::object()},
                           {"clientInfo", {{"name", std::string{kClientName}}, {"version", build::kVersion}}}};
        auto initialized = transports.at(index)->request(take_id(), "initialize", params, options.list_timeout);
        if (!initialized) return std::unexpected(list_failure(index, initialized.error()));
        auto notified = transports.at(index)->notify("notifications/initialized", options.list_timeout);
        if (!notified) return std::unexpected(list_failure(index, notified.error()));
        {
            std::scoped_lock lock(mutex);
            states.at(index).initialized = true;
            states.at(index).state = core::McpServerState::connected;
            report_states();
        }
        return {};
    }

    /* One server's list, on its request thread: the server is admitted, so its handshake is made and its tools are
       read. */
    [[nodiscard]] std::expected<std::vector<core::McpToolSpec>, core::Error> list_tools_now(std::size_t index) {
        if (auto ready = ensure_initialized(index); !ready) return std::unexpected(std::move(ready.error()));
        auto result =
            transports.at(index)->request(take_id(), "tools/list", nlohmann::json::object(), options.list_timeout);
        if (!result) return std::unexpected(list_failure(index, result.error()));
        auto specs = parse_tool_list(*result);
        if (!specs) return std::unexpected(list_failure(index, specs.error()));
        {
            std::scoped_lock lock(mutex);
            auto& state = states.at(index);
            const bool changed = !state.has_listed || !same_tools(state.tools, *specs);
            state.tools = *specs;
            state.has_listed = true;
            if (changed) ++state.revision;
            state.state = core::McpServerState::connected;
            report_states();
        }
        return specs;
    }

    /* A call refused before any request: one Warn (naming the tool only when its name is safe to log), and the
       status the metric counts. */
    core::Error refused(const std::string& server, const std::string& tool, core::ErrorCode code,
                        std::string_view why) const {
        if (loggable(tool)) {
            tel::Warn("mcp: call server={} tool={} code={}: {}", server, tool, code_name(code), why);
        } else {
            tel::Warn("mcp: call server={} code={}: {}", server, code_name(code), why);
        }
        telemetry->mcp_tool_call(core::mcp_call_status(code));
        return core::Error{code, std::string{why}};
    }

    /* One server's call, on its request thread; `name` is that server's, for the records. */
    [[nodiscard]] std::expected<core::McpToolResult, core::Error> call_tool_now(std::size_t index,
                                                                                const std::string& name,
                                                                                const std::string& tool,
                                                                                const std::string& arguments_json) {
        if (auto ready = ensure_initialized(index); !ready) {
            telemetry->mcp_tool_call(core::mcp_call_status(ready.error().code));
            return std::unexpected(std::move(ready.error()));
        }
        if (!loggable(tool)) {
            return std::unexpected(
                refused(name, tool, core::ErrorCode::mcp_tool_unknown, "the tool name is not usable"));
        }
        bool known = true;
        {
            std::scoped_lock lock(mutex);
            const auto& state = states.at(index);
            if (state.has_listed) {
                known = std::ranges::any_of(state.tools,
                                            [&tool](const core::McpToolSpec& spec) { return spec.name == tool; });
            }
        }
        if (!known) {
            return std::unexpected(
                refused(name, tool, core::ErrorCode::mcp_tool_unknown, "the server lists no such tool"));
        }
        auto arguments = nlohmann::json::parse(arguments_json, nullptr, /*allow_exceptions=*/false);
        if (arguments.is_discarded() || !arguments.is_object()) {
            return std::unexpected(refused(name, tool, core::ErrorCode::tool_arguments_invalid,
                                           "the tool arguments are not a JSON object"));
        }
        const auto& server = options.servers.at(index);
        const auto params = nlohmann::json{{"name", tool}, {"arguments", arguments}};
        const auto started = clock();
        auto result = transports.at(index)->request(take_id(), "tools/call", params, server.call_timeout);
        const auto elapsed = std::chrono::duration<double>(clock() - started);
        if (!result) {
            {
                /* A call the transport could not answer leaves the server failed; the next call re-initializes, so
                   a stdio child that ended and is started again gets a fresh handshake. */
                std::scoped_lock lock(mutex);
                states.at(index).state = core::McpServerState::failed;
                states.at(index).initialized = false;
                report_states();
            }
            telemetry->observe_mcp_tool_latency(elapsed);
            const auto status = core::mcp_call_status(result.error().code);
            telemetry->mcp_tool_call(status);
            tel::Warn("mcp: call server={} tool={} code={}: {}", name, tool, result.error().code_name(),
                      result.error().message);
            return std::unexpected(std::move(result.error()));
        }
        auto answer = parse_tool_result(*result);
        telemetry->observe_mcp_tool_latency(elapsed);
        if (!answer) {
            telemetry->mcp_tool_call(core::McpCallStatus::error);
            tel::Warn("mcp: call server={} tool={} code={}: {}", name, tool, answer.error().code_name(),
                      answer.error().message);
            return std::unexpected(std::move(answer.error()));
        }
        telemetry->mcp_tool_call(core::McpCallStatus::ok);
        tel::Debug("mcp: call server={} tool={} status={}", name, tool,
                   core::mcp_call_status_name(core::McpCallStatus::ok));
        return answer;
    }
};

McpClient::McpClient(std::shared_ptr<http::IHttpTransport> transport, McpClientOptions options,
                     std::shared_ptr<core::ITelemetry> telemetry, steady_clock_fn clock)
    : impl_(std::make_unique<Impl>(std::move(transport), std::move(options), std::move(telemetry), std::move(clock))) {}

McpClient::~McpClient() {
    stop();
}

void McpClient::stop() {
    /* The request threads join first: a request still running reads the configured headers or the child that is
       stopped below, and each thread drains only its own server's queue, so the wait is as long as the slowest
       server's, not the sum of them. Each transport then terminates and reaps what it owns within its own bound, and
       the client's copies of every secret are wiped. */
    for (auto& worker : impl_->workers)
        worker->stop();
    for (auto& transport : impl_->transports)
        transport->stop();
    for (auto& server : impl_->options.servers) {
        for (auto& [name, value] : server.headers)
            platform::wipe_string(value);
        for (auto& [name, value] : server.env)
            platform::wipe_string(value);
    }
}

std::vector<core::McpServerStatus> McpClient::servers() const {
    std::scoped_lock lock(impl_->mutex);
    std::vector<core::McpServerStatus> statuses;
    statuses.reserve(impl_->options.servers.size());
    for (std::size_t index = 0; index < impl_->options.servers.size(); ++index) {
        const auto& server = impl_->options.servers.at(index);
        const auto& state = impl_->states.at(index);
        statuses.push_back(core::McpServerStatus{server.name, server.transport, state.state, state.revision});
    }
    return statuses;
}

aw::tpl::threading::tasks::Task<std::expected<std::vector<core::McpToolSpec>, core::Error>>
McpClient::list_tools(std::string server) {
    /* The admission runs before any request thread is asked, so a refusal waits behind nobody. */
    auto admitted = impl_->admit_list(server);
    if (!admitted) co_return std::unexpected(std::move(admitted.error()));
    co_return co_await impl_->worker_for(*admitted).run(
        [this, index = *admitted]() { return impl_->list_tools_now(index); });
}

aw::tpl::threading::tasks::Task<std::expected<core::McpToolResult, core::Error>>
McpClient::call_tool(std::string server, std::string tool, std::string arguments_json) {
    auto admitted = impl_->admit_call(server, tool);
    if (!admitted) co_return std::unexpected(std::move(admitted.error()));
    co_return co_await impl_->worker_for(*admitted).run([this, index = *admitted, server = std::move(server),
                                                         tool = std::move(tool),
                                                         arguments_json = std::move(arguments_json)]() {
        return impl_->call_tool_now(index, server, tool, arguments_json);
    });
}

} // namespace aw::smlq_sfw::infra::mcp
