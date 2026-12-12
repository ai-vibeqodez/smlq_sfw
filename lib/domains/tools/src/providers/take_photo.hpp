/** @file take_photo.hpp make_take_photo_tool — the photo tool over the generator, the describer, the character spec, the
    store, the model client and the bus */

#ifndef TOOLS_SRC_PROVIDERS_TAKE_PHOTO_HPP
#define TOOLS_SRC_PROVIDERS_TAKE_PHOTO_HPP

/* What `take_photo` reads through: the picture family the root passed — the brief, the generator, the describer and
   the husband's id the request is authorised by (RULE-CONTENT-08) — plus the bus, the store and the client the factory
   hands every provider of its kind. Every seam is injected and none of it a ComfyUI, llama.cpp or TDLib type. */

#include "providers/tool_provider.hpp"
#include "tools/tool_executor.hpp"

#include "core/storage/memory_store.hpp"

#include <aw/tobus/event_bus.hpp>

#include <memory>
#include <string>
#include <utility>

namespace aw::smlq_sfw::tools {

struct PhotoToolDeps {
    std::shared_ptr<aw::tobus::IEventBus> bus;
    std::shared_ptr<core::IMemoryStore> memory;
    std::shared_ptr<core::llm::ILLMClient> llm;
    std::shared_ptr<core::ICharacterSpec> spec;
    std::shared_ptr<core::image::IImageGenerator> generator;
    std::shared_ptr<core::media::IImageDescriber> describer;
    core::UserId husband_user_id{};
};

/* One picture request, as the tool hands it to the job that makes it. */
struct PhotoRequest {
    core::TraceId trace_id;
    core::ChatId chat_id{};
    std::string scene;
    std::string style;
};

/* The tool: the husband's call answers at once and the job outlives it, so the provider's `stop()` is what ends a
   job still running at shutdown. */
[[nodiscard]] std::unique_ptr<IToolProvider> make_take_photo_tool(PhotoToolDeps deps);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_TAKE_PHOTO_HPP
