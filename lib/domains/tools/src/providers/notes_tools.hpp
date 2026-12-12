/** @file notes_tools.hpp make_*_tool — the two note tools, over the store and the model client they share */

#ifndef TOOLS_SRC_PROVIDERS_NOTES_TOOLS_HPP
#define TOOLS_SRC_PROVIDERS_NOTES_TOOLS_HPP

/* The note store's two actions: `remember_note` keeps a reference snippet the user asked her to keep, and
   `search_notes` finds one by exact keyword (the codes and flags embeddings are worst at) or by meaning, keyword hits
   first. Each is its own provider file, so a failure or a bound of one is never a branch in the other. What they share
   is here: the store they write and read and the client that embeds the text, both injected, so `domains/tools` names
   no SQLite type and reaches no embedding server of its own. */

#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "providers/tool_provider.hpp"

#include <memory>

namespace aw::smlq_sfw::tools {

/* One reference snippet, stored in the triggering chat and then embedded so the semantic search can reach it. A failed
   embedding leaves the note itself: it is still found by keyword. */
[[nodiscard]] std::unique_ptr<IToolProvider> make_remember_note_tool(std::shared_ptr<core::IMemoryStore> memory,
                                                                     std::shared_ptr<core::llm::ILLMClient> llm);

/* The chat's notes for a query, keyword matches first and semantic ones for the remaining places, at most five, each
   cut to the answer's own bound. A failed embedding is a keyword-only answer, never a failed call. */
[[nodiscard]] std::unique_ptr<IToolProvider> make_search_notes_tool(std::shared_ptr<core::IMemoryStore> memory,
                                                                    std::shared_ptr<core::llm::ILLMClient> llm);

} // namespace aw::smlq_sfw::tools

#endif // TOOLS_SRC_PROVIDERS_NOTES_TOOLS_HPP
