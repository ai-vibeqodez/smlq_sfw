/** @file tool_index.hpp ToolIndex — every catalog tool embedded once, so a lookup ranks them by meaning */

#ifndef BRAIN_SRC_TOOLS_TOOL_INDEX_HPP
#define BRAIN_SRC_TOOLS_TOOL_INDEX_HPP

/* The catalog's retrieval index, Brain's own: it reads the snapshot the turn already has and embeds each real tool
   once through the injected `ILLMClient::embed`, the same call recall makes. The build is lazy — the first lookup
   pays it — all or nothing, and keyed on `ToolCatalog::version`, so a catalog that grew (an MCP server's tools,
   task 140) is rebuilt on its next lookup while eight rounds of one message reuse what they have. Nothing is
   persisted: a restart rebuilds it.
   Single lane: the turns of the bot run one at a time, so the index needs no lock; a second concurrent caller would
   need one. */

#include "core/llm/illm_client.hpp"
#include "core/tools/tool.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace aw::smlq_sfw::brain {

class ToolIndex final {
public:
    explicit ToolIndex(std::shared_ptr<core::llm::ILLMClient> llm);

    /* The names of the catalog's tools that best match `query`, best first, at most `top_k`. The query is embedded
       once per call; a tool whose vector cannot be compared — a zero norm, a non-finite component, another length —
       is never ranked, and a tie keeps the catalog's order. The catalog arrives by value: the coroutine outlives its
       caller's frame. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<std::string>, core::Error>>
    find(core::ToolCatalog catalog, core::TraceId trace_id, std::string query, std::size_t top_k = 3);

private:
    struct Entry {
        std::string name;
        std::vector<float> vector;
    };

    /* The whole index, or the error that stopped it: a partial index would hide the tools it did not reach, so a
       failed build leaves nothing behind and the next lookup starts it again. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<void, core::Error>> build(core::ToolCatalog catalog,
                                                                                          core::TraceId trace_id);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, core::Error>>
    embed(std::string text, core::TraceId trace_id) const;

    std::shared_ptr<core::llm::ILLMClient> llm_;
    /* The version the entries were built from; absent until the first successful build. */
    std::optional<std::int32_t> version_;
    std::vector<Entry> entries_;
};

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_SRC_TOOLS_TOOL_INDEX_HPP
