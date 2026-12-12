/** @file tool_exposure.hpp the exposure bound, the mode it selects and the cut that keeps a retrieved catalog inside it */

#ifndef BRAIN_SRC_TOOLS_TOOL_EXPOSURE_HPP
#define BRAIN_SRC_TOOLS_TOOL_EXPOSURE_HPP

/* The prompt's Task-instructions reserve — not the registry — is the bound on what a request carries. A catalog that
   fits is exposed whole and the model calls a tool directly; one over the bound is retrieved by intent: the request
   carries `find_tools` alone, and a lookup replaces the exposure with the metatool plus the best matches
   (docs/EVENT_FLOW.md § The tool loop). */

#include "core/tools/tool.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::brain {

/* The exposure bound, paid from the 700-token Task-instructions reserve ([MEMORY.md § Prompt budget]): at most eight
   tools and 1,200 characters of the `tools` payload. */
inline constexpr std::size_t kMaxExposedTools = 8;
inline constexpr std::size_t kMaxExposedChars = 1200;

/* How a turn offers the catalog: whole, or by retrieval. The mode is read once from one catalog snapshot, so a
   registration cannot land between two rounds and make the replay disagree with what the first request offered. */
enum class ToolMode : std::uint8_t { static_catalog, retrieval };

/* A character is a code point, as the reply's cap and the schema's maxLength count them: a Russian description is
   two bytes a character, and counting bytes would drop a tool the payload has room for. */
[[nodiscard]] std::size_t code_points(std::string_view text);

/* What a set of tools costs the `tools` payload — each spec's name, description and parameter schema plus the JSON
   frame around it — in code points, the way the reply's own caps are counted. */
[[nodiscard]] std::size_t payload_chars(const std::vector<core::ToolSpec>& specs);

/* Static while the whole catalog fits the bound, retrieval above it. */
[[nodiscard]] ToolMode tool_mode(const core::ToolCatalog& catalog);

/* The longest prefix of `ranked` the bound holds — the caller orders it best first, so the tail is what a retrieval
   drops. Its first entry is the metatool, which always fits. */
[[nodiscard]] std::vector<core::ToolSpec> fit_exposure(std::vector<core::ToolSpec> ranked);

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_SRC_TOOLS_TOOL_EXPOSURE_HPP
