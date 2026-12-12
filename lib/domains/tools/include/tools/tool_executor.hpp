/** @file tool_executor.hpp create_tool_executor — the tools domain's one production factory */

#ifndef TOOLS_TOOL_EXECUTOR_HPP
#define TOOLS_TOOL_EXECUTOR_HPP

/* What the composition root asks this domain for: one executor over the providers a build ships. The domain owns the
   registry, the argument gate, the providers and the one execution path; the root owns the object and hands it to
   Brain as `core::IToolExecutor`, so neither side links the other (docs/DOMAIN_BOUNDARIES.md). */

#include "core/channel/queries.hpp"
#include "core/character/character_spec.hpp"
#include "core/image/iimage_generator.hpp"
#include "core/llm/illm_client.hpp"
#include "core/media/imedia.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"

#include <cstdint>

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

/* The production set: the registry of every provider this build ships, the argument gate every call passes before a
   provider sees it, and the one execution path with its per-call deadline and its result cap.
   `queries` is the channel's read side and `bus` the one path a state-changing tool publishes its command on;
   `memory` and `llm` are the note store and the client that embeds a note, so a tool that keeps something reads and
   writes through the same seams the reply does. `photo` is the picture family's and `voice` the speech family's —
   absent, the catalog has no `take_photo` and no `record_audio`. All are injected, and none is named above this factory: the domain includes
   `core::channel::IChannelQueries`, `core::IMemoryStore` and `core::llm::ILLMClient` and knows no TDLib, SQLite or HTTP
   type. `telemetry` is where every call is one `tool_calls_total{tool,status}` and one `tool_latency_seconds{tool}`;
   the tool label is the registry's own bounded enum, never a name the model wrote.
   The executor's `stop()` ends a photo job a turn left running; the root calls it once Brain's lane has stopped. */
[[nodiscard]] std::shared_ptr<core::IToolExecutor>
create_tool_executor(std::shared_ptr<core::ITelemetry> telemetry,
                     std::shared_ptr<core::channel::IChannelQueries> queries, std::shared_ptr<aw::tobus::IEventBus> bus,
                     std::shared_ptr<core::IMemoryStore> memory, std::shared_ptr<core::llm::ILLMClient> llm,
                     PhotoDeps photo = {}, VoiceDeps voice = {});

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_TOOL_EXECUTOR_HPP
