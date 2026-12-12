/** @file workflow.hpp The template contract: what a request fills into a versioned template, and the allowlist of
    nodes and inputs the filled graph is checked against before anything is submitted */

#ifndef INFRA_COMFY_SRC_WORKFLOW_HPP
#define INFRA_COMFY_SRC_WORKFLOW_HPP

/* Private to infra/comfy. A prompt is user-influenced text reaching a renderer, and the template is a file on a
   volume another process writes: so the caller never builds a graph, the template's nodes and inputs are admitted by
   name, and the few values that could cost the card — a side, a batch, a seed, a prompt — are checked here. */

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::comfy {

/* What one request puts into a template. */
struct PromptFill {
    std::string prompt;
    std::string negative_prompt;
    std::uint64_t seed = 0;
};

/* A template, filled and admitted: the graph as it is posted under `prompt`, and the id of the one `SaveImage` node
   the job's picture is read back from. */
struct Workflow {
    nlohmann::json graph;
    std::string saver;
};

/* The three placeholders a template may hold: `{{prompt}}` in the text input the positive prompt belongs to,
   `{{negative_prompt}}` in the negative one, and `{{seed}}` — written as text, sent as a number — in every sampler's
   seed. A template must take a prompt; the other two are its own to use. */
inline constexpr std::string_view kPromptPlaceholder = "{{prompt}}";
inline constexpr std::string_view kNegativePlaceholder = "{{negative_prompt}}";
inline constexpr std::string_view kSeedPlaceholder = "{{seed}}";

/* The most nodes one template may hold: a text-to-image graph is ten to twenty, and a graph past this is not one. */
inline constexpr std::size_t kMaxNodes = 64;

/* A template's name as a request writes it: the file it names is `<name>.json` under the workflow directory, so it is
   a plain name — no separator, no dot of its own, at most 64 characters — and the empty text names nothing. */
[[nodiscard]] std::expected<void, std::string> check_template_name(std::string_view name);

/* Parses a template, fills its placeholders and checks the graph. The error names a node, an input or a rule — never
   a value, because the prompt and the model files are not a log line's business. */
[[nodiscard]] std::expected<Workflow, std::string> build_workflow(std::string_view template_json,
                                                                  const PromptFill& fill);

/* Unicode code points, not bytes: a bound on a prompt is a bound on what it says. A malformed sequence counts its
   bytes, which can only over-count. */
[[nodiscard]] std::size_t count_code_points(std::string_view text) noexcept;

} // namespace aw::smlq_sfw::infra::comfy

#endif // INFRA_COMFY_SRC_WORKFLOW_HPP
