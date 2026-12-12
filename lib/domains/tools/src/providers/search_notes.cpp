/** @file search_notes.cpp search_notes — the chat's notes by keyword first, then by meaning */

#include "providers/notes_tools.hpp"
#include "providers/tool_json.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

namespace llm = aw::smlq_sfw::core::llm;
namespace tasks = aw::tpl::threading::tasks;
using nlohmann::json;

/* The query's range and the answer's own bounds: five notes, each cut to a snippet the model reads without spending a
   turn's result budget on one note. The numbers are the tool's, not settings. */
constexpr std::string_view kDescription = "Найти заметки этого чата по слову или по смыслу: до 5 штук.";
constexpr std::string_view kParameters =
    R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"],"additionalProperties":false})";
constexpr std::array<std::string_view, 1> kAllowedKeys{"query"};
constexpr std::size_t kMaxQueryChars = 200;
constexpr std::size_t kMaxNotes = 5;
constexpr std::size_t kMaxNoteAnswerChars = 400;

/* A note is the chat's, like a message: the invocation's chat is the only one either read can name. The keyword half
   comes first because a code, a flag or a name is what an embedding is worst at; the semantic half fills the places
   it left, and a failed embedding costs the answer those places and never the keyword hits. */
/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "заметки, найти, код, ссылка";

class SearchNotes final : public IToolProvider {
public:
    SearchNotes(std::shared_ptr<core::IMemoryStore> memory, std::shared_ptr<llm::ILLMClient> llm)
        : memory_(std::move(memory)),
          llm_(std::move(llm)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::search_notes, core::ToolSpec{"search_notes", std::string{kDescription},
                                                              std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        auto argued = read_string(arguments, "query");
        if (!argued) co_return std::move(argued.error());
        const auto chars = code_points(*argued);
        if (chars == 0 || chars > kMaxQueryChars) {
            co_return refusal("the query is 1–" + std::to_string(kMaxQueryChars) + " characters and no more",
                              code_name(core::ErrorCode::tool_arguments_invalid));
        }

        const auto trace = invocation.trace_id;
        auto keyword = co_await memory_->notes_matching(trace, invocation.chat_id, *argued, kMaxNotes);
        if (!keyword) co_return std::unexpected(std::move(keyword.error()));
        std::vector<core::Note> notes = std::move(*keyword);

        if (notes.size() < kMaxNotes) {
            notes = co_await by_meaning(trace, invocation.chat_id, std::move(*argued), std::move(notes));
        }

        auto list = json::array();
        for (const auto& note : notes) {
            list.push_back(json{{"text", cut_code_points(note.text, kMaxNoteAnswerChars)}});
        }
        tel::Debug("tools: search_notes trace_id={} notes={}", trace, notes.size());
        co_return core::ToolResult{"", json{{"notes", std::move(list)}}.dump(), false};
    }

private:
    /* The places keyword search left, best score first; a note both halves found is answered once, in the keyword
       position it already holds. The hits travel by value: a coroutine frame must own everything it suspends on. */
    [[nodiscard]] tasks::Task<std::vector<core::Note>> by_meaning(core::TraceId trace, core::ChatId chat_id,
                                                                  std::string query, std::vector<core::Note> found) {
        auto embedded = co_await llm_->embed(llm::EmbeddingRequest{.trace_id = trace, .input = std::move(query)});
        if (!embedded) {
            tel::Warn("tools: notes search without an embedding trace_id={} code={}", trace,
                      embedded.error().code_name());
            co_return found;
        }
        auto similar = co_await memory_->similar_notes(trace, chat_id, embedded->model, std::move(embedded->vector),
                                                       kMaxNotes - found.size());
        if (!similar) {
            tel::Warn("tools: notes search without the semantic half trace_id={} code={}", trace,
                      similar.error().code_name());
            co_return found;
        }
        for (auto& hit : *similar) {
            if (found.size() == kMaxNotes) break;
            const auto known =
                std::ranges::find_if(found, [id = hit.note.id](const core::Note& note) { return note.id == id; });
            if (known != found.end()) continue;
            found.push_back(std::move(hit.note));
        }
        co_return found;
    }

    std::shared_ptr<core::IMemoryStore> memory_;
    std::shared_ptr<llm::ILLMClient> llm_;
};

} // namespace

std::unique_ptr<IToolProvider> make_search_notes_tool(std::shared_ptr<core::IMemoryStore> memory,
                                                      std::shared_ptr<core::llm::ILLMClient> llm) {
    return std::make_unique<SearchNotes>(std::move(memory), std::move(llm));
}

} // namespace aw::smlq_sfw::tools
