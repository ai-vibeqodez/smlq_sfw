/** @file photo_prompt.hpp The three model texts of a photo job — the prompt engineered from the brief, the instruction a
    picture is described under, and the verdict on that description — with the two answers read back */

#ifndef TOOLS_SRC_PROVIDERS_PHOTO_PROMPT_HPP
#define TOOLS_SRC_PROVIDERS_PHOTO_PROMPT_HPP

/* A picture's prompt is the model's writing: the brief is prose a renderer cannot read, the conversation is Russian
   and the request a sentence, so one bounded side call turns the three into the positive and negative prompt the
   generator takes, and a second reads the description of what came back and says whether it is the character. Both
   answer one JSON object the adapter's schema fixes (docs/LLM.md § Structured side calls); what they wrote never
   reaches a log line. */

#include "core/error.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::tools {

namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;

/* What one picture is asked as: the prompt the renderer reads and the one it is steered away with. */
struct PhotoPrompt {
    std::string prompt;
    std::string negative_prompt;
};

/* Whether the picture is the character in the scene, and when it is not, the one correction the next prompt needs. */
struct PhotoVerdict {
    bool accepted = false;
    std::string fix;
};

/* The one template of the workflow volume a picture is asked from: an operator who versions it publishes the new
   version under this name. */
inline constexpr std::string_view kPhotoWorkflow = "portrait_v1";
/* Attempts per job — the first prompt and two re-engineered ones. Each is a job to the generator, whose own caps count
   it: the fourth picture inside the hour waits for its turn like any other. */
inline constexpr std::size_t kPhotoAttempts = 3;

/* The instruction a picture is described under: an inventory in the specification's own terms, the sides as the viewer
   sees them, which is what the verdict holds against the mirroring rules. It is part of the describer's cache identity,
   so a changed instruction is a new description. */
[[nodiscard]] std::string_view photo_description_prompt();

/* The prompt engineered from the brief, the conversation and the request — or re-engineered once
   `previous_description` names what the last picture showed and `fix` what was wrong with it. One bounded side call. */
[[nodiscard]] tasks::Task<std::expected<PhotoPrompt, core::Error>>
engineer_photo_prompt(std::shared_ptr<core::llm::ILLMClient> llm, std::string_view brief, std::string_view conversation,
                      std::string_view scene, std::string_view style, std::string_view previous_description,
                      std::string_view fix, core::TraceId trace_id, threading::CancellationToken cancel);

/* The verdict on a description of a picture: accepted only when it shows the character's core in the scene. */
[[nodiscard]] tasks::Task<std::expected<PhotoVerdict, core::Error>>
judge_photo(std::shared_ptr<core::llm::ILLMClient> llm, std::string_view brief, std::string_view scene,
            std::string_view style, std::string_view description, core::TraceId trace_id,
            threading::CancellationToken cancel);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_PHOTO_PROMPT_HPP
