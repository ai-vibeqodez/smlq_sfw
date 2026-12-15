/** @file tool_executor.hpp create_tool_executor — the tools domain's one production factory */

#ifndef TOOLS_TOOL_EXECUTOR_HPP
#define TOOLS_TOOL_EXECUTOR_HPP

/* What the composition root asks this domain for: one executor over the providers a build ships. The domain owns the
   registry, the argument gate, the providers and the one execution path; the root owns the object and hands it to
   Brain as `core::IToolExecutor`, so neither side links the other (docs/DOMAIN_BOUNDARIES.md). */

#include "core/channel/management.hpp"
#include "core/channel/queries.hpp"
#include "core/character/character_spec.hpp"
#include "core/image/iimage_generator.hpp"
#include "core/llm/illm_client.hpp"
#include "core/mcp/mcp.hpp"
#include "core/media/imedia.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"

#include <chrono>
#include <cstdint>
#include <functional>

#include <aw/tobus/event_bus.hpp>

#include <memory>

namespace aw::smlq_sfw::tools {

/* What `take_photo` needs beside the bus, the store and the client the factory already takes: the character spec, the
   generator and the describer the root built, and the husband's user id — the identity the tool authorises a picture
   by, never a text (RULE-CONTENT-08). A family with any pointer missing registers no tool. */
struct PhotoDeps {
    std::shared_ptr<core::ICharacterSpec> spec;
    std::shared_ptr<core::image::IImageGenerator> generator;
    std::shared_ptr<core::media::IImageDescriber> describer;
    core::UserId husband_user_id{};
};

/* What `record_audio` needs beside the bus: the synthesizer the root built while `voice.enabled` is on, the section's
   text bound and the husband's user id — the same identity, never a text (RULE-CONTENT-08). A family with its client
   missing registers no tool. */
struct VoiceDeps {
    std::shared_ptr<core::media::ITTSClient> tts;
    std::uint32_t max_chars = 1000;
    core::UserId husband_user_id{};
};

/* What the MCP family needs beside the executor: the client the root built while `mcp.enabled` is on and the steady
   clock the per-server refresh window is measured on. Absent, no MCP provider is built and the catalog holds the local
   tools alone — the state a build with MCP off stays in. */
struct McpDeps {
    std::shared_ptr<core::IMcpClient> client;
    std::function<std::chrono::steady_clock::time_point()> clock;
};

/* What the management family needs: the channel's owner-command half. Absent, the catalog carries no management tool
   — a fake channel with no management half registers none rather than a broken one. */
struct ManagementDeps {
    std::shared_ptr<core::IChannelManagement> management;
};

/* The production set: the registry of every provider this build ships, the argument gate every call passes before a
   provider sees it, and the one execution path with its per-call deadline and its result cap.
   `queries` is the channel's read side and `bus` the one path a state-changing tool publishes its command on;
   `memory` and `llm` are the note store and the client that embeds a note, so a tool that keeps something reads and
   writes through the same seams the reply does. `photo` is the picture family's, `voice` the speech family's and
   `mcp` the MCP servers' — absent, the catalog has no `take_photo`, no `record_audio` and no MCP tool. All are
   injected, and none is named above this factory: the domain includes `core::channel::IChannelQueries`,
   `core::IMemoryStore`, `core::llm::ILLMClient` and `core::IMcpClient` and knows no TDLib, SQLite, HTTP or MCP
   transport type. `telemetry` is where every call is one `tool_calls_total{tool,status}` and one
   `tool_latency_seconds{tool}`; the tool label is the registry's own bounded enum (`mcp` for every MCP tool), never a
   name the model wrote. The executor's `stop()` joins the MCP refresh and ends a photo job a turn left running; the
   root calls it once Brain's lane has stopped, before the MCP client terminates its children. */
[[nodiscard]] std::shared_ptr<core::IToolExecutor>
create_tool_executor(std::shared_ptr<core::ITelemetry> telemetry,
                     std::shared_ptr<core::channel::IChannelQueries> queries, std::shared_ptr<aw::tobus::IEventBus> bus,
                     std::shared_ptr<core::IMemoryStore> memory, std::shared_ptr<core::llm::ILLMClient> llm,
                     PhotoDeps photo = {}, VoiceDeps voice = {}, McpDeps mcp = {}, ManagementDeps management = {});

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_TOOL_EXECUTOR_HPP
