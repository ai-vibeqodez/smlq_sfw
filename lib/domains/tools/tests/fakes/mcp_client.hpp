/** @file mcp_client.hpp FakeMcpClient — the scripted core::IMcpClient the tools cases drive: the servers it lists, the
    revision a changed list bumps, the answer or failure one call returns, and every request it heard */

/* Hand-written guard: llvm-header-guard only derives guards from include/ paths, which a test header does not have. */
#ifndef TOOLS_TESTS_FAKES_MCP_CLIENT_HPP
#define TOOLS_TESTS_FAKES_MCP_CLIENT_HPP

#include "core/mcp/mcp.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tools_test {

struct FakeMcpClient final : aw::smlq_sfw::core::IMcpClient {
    struct Server {
        aw::smlq_sfw::core::McpTransport transport = aw::smlq_sfw::core::McpTransport::http;
        aw::smlq_sfw::core::McpServerState state = aw::smlq_sfw::core::McpServerState::failed;
        std::vector<aw::smlq_sfw::core::McpToolSpec> tools;
        std::vector<aw::smlq_sfw::core::McpToolSpec> listed;
        std::optional<aw::smlq_sfw::core::Error> list_error;
        std::uint64_t revision = 0;
        bool has_listed = false;
    };

    struct Call {
        std::string server;
        std::string tool;
        std::string arguments;

        [[nodiscard]] friend bool operator==(const Call&, const Call&) = default;
    };

    mutable std::mutex mutex;
    std::vector<std::string> order;
    std::map<std::string, Server> configured;
    std::vector<Call> calls;
    std::vector<std::string> list_requests;
    std::optional<aw::smlq_sfw::core::McpToolResult> answer;
    std::optional<aw::smlq_sfw::core::Error> call_error;

    void add_server(std::string name, std::vector<aw::smlq_sfw::core::McpToolSpec> tools,
                    aw::smlq_sfw::core::McpServerState state = aw::smlq_sfw::core::McpServerState::failed,
                    aw::smlq_sfw::core::McpTransport transport = aw::smlq_sfw::core::McpTransport::http) {
        std::scoped_lock lock(mutex);
        order.push_back(name);
        Server entry;
        entry.transport = transport;
        entry.state = state;
        entry.tools = std::move(tools);
        configured[name] = std::move(entry);
    }

    void set_tools(const std::string& name, std::vector<aw::smlq_sfw::core::McpToolSpec> tools) {
        std::scoped_lock lock(mutex);
        configured.at(name).tools = std::move(tools);
    }

    void set_state(const std::string& name, aw::smlq_sfw::core::McpServerState state) {
        std::scoped_lock lock(mutex);
        configured.at(name).state = state;
    }

    void set_list_error(const std::string& name, std::optional<aw::smlq_sfw::core::Error> error) {
        std::scoped_lock lock(mutex);
        configured.at(name).list_error = std::move(error);
    }

    void set_answer(aw::smlq_sfw::core::McpToolResult result) {
        std::scoped_lock lock(mutex);
        answer = std::move(result);
    }

    void set_call_error(std::optional<aw::smlq_sfw::core::Error> error) {
        std::scoped_lock lock(mutex);
        call_error = std::move(error);
    }

    [[nodiscard]] std::vector<Call> recorded_calls() const {
        std::scoped_lock lock(mutex);
        return calls;
    }

    [[nodiscard]] std::size_t list_count() const {
        std::scoped_lock lock(mutex);
        return list_requests.size();
    }

    [[nodiscard]] std::uint64_t revision_of(const std::string& name) const {
        std::scoped_lock lock(mutex);
        return configured.at(name).revision;
    }

    [[nodiscard]] std::vector<aw::smlq_sfw::core::McpServerStatus> servers() const override {
        std::scoped_lock lock(mutex);
        std::vector<aw::smlq_sfw::core::McpServerStatus> statuses;
        statuses.reserve(order.size());
        for (const auto& name : order) {
            const auto& server = configured.at(name);
            statuses.push_back(
                aw::smlq_sfw::core::McpServerStatus{name, server.transport, server.state, server.revision});
        }
        return statuses;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::vector<aw::smlq_sfw::core::McpToolSpec>, aw::smlq_sfw::core::Error>>
    list_tools(std::string server) override {
        std::scoped_lock lock(mutex);
        list_requests.push_back(server);
        const auto found = configured.find(server);
        if (found == configured.end() || found->second.state == aw::smlq_sfw::core::McpServerState::disabled) {
            co_return std::unexpected(
                aw::smlq_sfw::core::Error{aw::smlq_sfw::core::ErrorCode::mcp_unavailable, "the server is disabled"});
        }
        if (found->second.list_error) {
            found->second.state = aw::smlq_sfw::core::McpServerState::failed;
            co_return std::unexpected(*found->second.list_error);
        }
        auto& state = found->second;
        const auto changed =
            !state.has_listed || !std::ranges::equal(state.listed, state.tools,
                                                     [](const aw::smlq_sfw::core::McpToolSpec& left,
                                                        const aw::smlq_sfw::core::McpToolSpec& right) {
                                                         return left.name == right.name &&
                                                                left.description == right.description &&
                                                                left.input_schema_json == right.input_schema_json;
                                                     });
        state.listed = state.tools;
        state.has_listed = true;
        if (changed) ++state.revision;
        state.state = aw::smlq_sfw::core::McpServerState::connected;
        co_return state.tools;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<aw::smlq_sfw::core::McpToolResult, aw::smlq_sfw::core::Error>>
    call_tool(std::string server, std::string tool, std::string arguments_json) override {
        std::scoped_lock lock(mutex);
        calls.push_back(Call{server, tool, arguments_json});
        const auto found = configured.find(server);
        if (found == configured.end() || found->second.state == aw::smlq_sfw::core::McpServerState::disabled) {
            co_return std::unexpected(
                aw::smlq_sfw::core::Error{aw::smlq_sfw::core::ErrorCode::mcp_unavailable, "the server is disabled"});
        }
        if (call_error) co_return std::unexpected(*call_error);
        co_return answer.value_or(aw::smlq_sfw::core::McpToolResult{"ok", false});
    }
};

} // namespace tools_test

#endif // TOOLS_TESTS_FAKES_MCP_CLIENT_HPP
