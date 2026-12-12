/** @file find_tools.hpp find_tools — Brain's own metatool: one lookup by intent, and the exposure it hands the next
    round */

#ifndef BRAIN_SRC_TOOLS_FIND_TOOLS_HPP
#define BRAIN_SRC_TOOLS_FIND_TOOLS_HPP

/* A catalog over the exposure bound is retrieved, never truncated: round 1 offers this metatool alone, the model says
   what it wants to do, and the lookup replaces the exposure with the metatool plus the best matches. Brain
   intercepts the call itself, so it never reaches `core::IToolExecutor` — the metatool decides what to offer, and the
   registry executes only what the exposure names (docs/EVENT_FLOW.md § The tool loop). */

#include "core/telemetry/itelemetry.hpp"
#include "core/tools/tool.hpp"
#include "core/types.hpp"
#include "tools/tool_index.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::brain {

/* The metatool's name, and its bounds: an intent of 1–200 code points, a mood of at most 120, three tools a lookup,
   one lookup a round and two a message. The caps live here and in no schema — the schema-to-grammar conversion can
   refuse a request that carries a `maxLength`. */
inline constexpr std::string_view kFindToolsName = "find_tools";
inline constexpr std::size_t kMaxIntentChars = 200;
inline constexpr std::size_t kMaxMoodChars = 120;
inline constexpr std::size_t kMaxFoundTools = 3;
inline constexpr std::size_t kMaxLookupsPerRound = 1;
inline constexpr std::size_t kMaxLookupsPerMessage = 2;

/* One call's answer, and what it does to the next request: the result the model reads, the names a lookup found (in
   score order), the fallback that exposes the whole catalog instead, and the lookup's own status — absent when no
   lookup ran, which is what an argument refusal is. */
struct ToolOutcome {
    core::ToolResult result;
    std::vector<std::string> expose;
    bool expose_all = false;
    std::optional<core::ToolLookupStatus> status;
};

/* The one spec a retrieval mode offers in round 1: `intent` required, `mood` optional, no other key. Its search text
   is empty — the metatool is not in the catalog the index ranks. */
[[nodiscard]] core::ToolSpec find_tools_spec();

/* One metatool call: the argument gate, the query text (`Действие: …` plus ` Настроение: …`), the lookup and the
   answer. A failed build and an empty ranking both answer `{"found_tools":[],"fallback":true}` with `expose_all` —
   the reply is never blocked by an embedder, and the model always has somewhere to go. Logging and metrics are the
   loop's, so this function is pure data. */
[[nodiscard]] aw::tpl::threading::tasks::Task<ToolOutcome> find_tools_call(std::shared_ptr<ToolIndex> index,
                                                                           core::ToolCatalog catalog,
                                                                           core::TraceId trace_id,
                                                                           std::string arguments_json);

/* What a lookup exposes: the metatool first, then the named tools in the order the ranking gave them, cut to the
   exposure bound — the tail is what a budget drops. */
[[nodiscard]] std::vector<core::ToolSpec> lookup_exposure(const core::ToolCatalog& catalog,
                                                          const std::vector<std::string>& names);

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_SRC_TOOLS_FIND_TOOLS_HPP
