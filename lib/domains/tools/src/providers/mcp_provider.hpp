/** @file mcp_provider.hpp McpToolProvider — the MCP servers' listed tools as a bounded, refreshed part of the catalog */

#ifndef TOOLS_SRC_PROVIDERS_MCP_PROVIDER_HPP
#define TOOLS_SRC_PROVIDERS_MCP_PROVIDER_HPP

/* The tools domain's side of MCP: each configured server's listed tools are normalized into the catalog's one name
   shape, reduced to the schema subset the model's grammar accepts, capped and merged. The provider owns discovery and
   its own refresh thread; a call runs through the route the registry keeps, never through a provider instance.
   Every failure is fail-open — a server that cannot be listed keeps its previous tools, one that is down loses only
   its own, and neither fails the start, the channel or a reply. */

#include "core/mcp/mcp.hpp"
#include "core/tools/tool.hpp"
#include "registry/tool_registry.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::tools {

/* The per-server and per-tool bounds of the merge; the registry holds the MCP and the catalog ceilings beside it. */
inline constexpr std::size_t kMaxMcpToolsPerServer = 16;
inline constexpr std::size_t kMaxMcpDescriptionChars = 256;
inline constexpr std::size_t kMaxMcpSchemaBytes = std::size_t{2} * 1024;
/* How often one server is listed again on the injected clock: a changed revision inside it stays unseen until then. */
inline constexpr std::chrono::seconds kMcpRefreshWindow{60};

class McpToolProvider final {
public:
    /* The steady clock the per-server refresh window is measured on, injected so a test drives it and the factory picks
       the real one — the domain reads no ambient time. */
    using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    McpToolProvider(std::shared_ptr<core::IMcpClient> client, std::shared_ptr<core::ITelemetry> telemetry,
                    clock_fn clock, ToolRegistry& registry);
    ~McpToolProvider();
    McpToolProvider(const McpToolProvider&) = delete;
    McpToolProvider& operator=(const McpToolProvider&) = delete;

    /* Starts the background refresh: the first pass runs immediately and every later one observes that a server went
       down or a changed revision appeared. Idempotent; a provider never started is refreshed only by `refresh()`. */
    void start();

    /* Joins the refresh thread and returns once no refresh is running, idempotent: the app calls the executor's stop
       once Brain's lane has stopped, before the MCP client terminates its children. */
    void stop();

    /* One refresh pass, synchronous on the caller's thread: the servers that went down or disappeared lose their
       tools, every server due on the injected clock is listed once, and the resulting catalog is merged under the
       registry's mutex. A failed list keeps that server's previous tools; an exception from the client is the same
       failed refresh. */
    void refresh();

    /* One routed MCP call: the invocation's trace is the log field, the executor's deadline is the call's bound, and a
       failure becomes an error `ToolResult` the model can read, never a chat message. A server that is no longer
       configured and enabled is refused before any request. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::ToolResult, core::Error>>
    call(std::string server, std::string remote_tool, core::ToolInvocation invocation, nlohmann::json arguments,
         aw::tpl::threading::CancellationToken cancel);

private:
    struct ServerBook {
        std::vector<McpToolEntry> entries;
        std::uint64_t revision = 0;
        std::chrono::steady_clock::time_point last_attempt;
        bool attempted = false;
        bool has_revision = false;
    };

    /* The background loop: one immediate pass, then a pass a second while the clock decides which server is due. */
    void run();

    /* One server's listed tools after normalization, schema reduction and its per-server cap, with the tally of the
       refused entries. */
    [[nodiscard]] std::vector<McpToolEntry> listed_entries(const std::string& server,
                                                           const std::vector<core::McpToolSpec>& listed);

    std::shared_ptr<core::IMcpClient> client_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    clock_fn clock_;
    ToolRegistry& registry_;
    /* Serialises refresh passes: the background thread is the ordinary caller, a test or a manual caller the other. */
    std::mutex refresh_mutex_;
    std::map<std::string, ServerBook> books_;
    /* The last desired catalog sent to the registry, refused entries included: an unchanged pass merges nothing, so
       an identical minute does not bump the catalog version or repeat a refusal. */
    std::vector<McpToolEntry> applied_;
    bool has_applied_ = false;
    std::thread thread_;
    std::mutex wake_mutex_;
    std::condition_variable wake_;
    bool stop_requested_ = false;
};

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_MCP_PROVIDER_HPP
