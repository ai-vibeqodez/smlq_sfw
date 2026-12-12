/** @file comfy_workflow_fuzz.cpp libFuzzer over the template contract: a template is a file from a volume another
    process writes, and every malformed shape must come back as a refusal, never as an exception or an unchecked read */

#include "workflow.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace comfy = aw::smlq_sfw::infra::comfy;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char*>(data), size};
    (void)comfy::check_template_name(text);
    (void)comfy::count_code_points(text);
    /* The same request for every template: what varies is the document the fuzzer writes. The prompt is the input
       too, so a placeholder substitution and the character bound are driven as well. */
    const comfy::PromptFill fill{.prompt = std::string{text}, .negative_prompt = {}, .seed = 7};
    (void)comfy::build_workflow(text, fill);
    return 0;
}
