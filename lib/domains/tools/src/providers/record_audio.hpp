/** @file record_audio.hpp make_record_audio_tool — the voice tool over the synthesizer, the bus and the husband's id */

#ifndef TOOLS_SRC_PROVIDERS_RECORD_AUDIO_HPP
#define TOOLS_SRC_PROVIDERS_RECORD_AUDIO_HPP

/* What `record_audio` reads through: the synthesizer the root built — behind `core`'s speech query, never a Wyoming
client — the bus every command leaves on, the husband's id the request is authorised by (RULE-CONTENT-08) and the
section's text bound, checked here before the synthesizer is asked. Every seam is injected and none is a socket, a
protocol frame or a TDLib type. */

#include "providers/tool_provider.hpp"

#include "core/media/imedia.hpp"

#include <aw/tobus/event_bus.hpp>

#include <cstdint>
#include <memory>
#include <utility>

namespace aw::smlq_sfw::tools {

struct VoiceToolDeps {
    std::shared_ptr<aw::tobus::IEventBus> bus;
    std::shared_ptr<core::media::ITTSClient> tts;
    core::UserId husband_user_id{};
    std::uint32_t max_chars = 1000;
};

/* The tool: its call waits for the note — seconds, inside the call's deadline — and ends with the command on the
   bus, so it needs no `stop()`. */
[[nodiscard]] std::unique_ptr<IToolProvider> make_record_audio_tool(VoiceToolDeps deps);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_RECORD_AUDIO_HPP
