/** @file iimage_generator.hpp IImageGenerator::generate — the text-to-image query, with its request and response */

#ifndef CORE_IMAGE_IIMAGE_GENERATOR_HPP
#define CORE_IMAGE_IIMAGE_GENERATOR_HPP

/* The image generator as a query on an injected interface, the same shape as ILLMClient: a tool asks for a picture
   and gets its file and its bytes or an Error, and never sees a socket, a URL, a job id or JSON. The ComfyUI adapter
   in infra/comfy implements it over the deployed workflow volume. */

#include "core/error.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace aw::smlq_sfw::core::image {

/* One picture to make. `workflow` names a versioned template of the configured workflow directory, never a graph of
   its own: the adapter reads the template and admits only the prompt, the negative prompt and the seed into it.
   `seed` absent means one of the adapter's own drawing. `chat_id` is the chat the job caps are kept per, and the two
   prompts are user-influenced text reaching a renderer — opaque here, bounded by the adapter, and never logged. */
struct ImageGenerationRequest {
    TraceId trace_id;
    ChatId chat_id = 0;
    std::string workflow;
    std::string prompt;
    std::string negative_prompt;
    std::optional<std::uint64_t> seed;
};

/* The picture: one PNG of at most 1024×1024 pixels. `path` is the file the adapter wrote it to, for the channel to
   upload — Brain never reads it — and `bytes` the same image, for a check made against it. Neither is ever logged. */
struct ImageGenerationResponse {
    std::string path;
    std::string bytes;
};

class IImageGenerator {
public:
    virtual ~IImageGenerator() = default;
    /* One picture, under the adapter's job caps: a request that has to wait for its turn waits, and the whole call is
       bounded by the adapter's job deadline. A failure is one Error with a stable code; the caller sees the final
       outcome, and nothing is retried — a second job would be a second picture. Throws OperationCanceledException when
       `cancel` fires before it is ready; a job already submitted is cancelled and purged at the service first. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<ImageGenerationResponse, Error>>
    generate(ImageGenerationRequest request, aw::tpl::threading::CancellationToken cancel) = 0;
};

} // namespace aw::smlq_sfw::core::image

#endif // CORE_IMAGE_IIMAGE_GENERATOR_HPP
