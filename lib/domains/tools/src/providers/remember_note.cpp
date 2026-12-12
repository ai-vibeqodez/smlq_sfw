/** @file remember_note.cpp remember_note — one reference snippet, stored in the chat and then embedded */

#include "providers/notes_tools.hpp"
#include "providers/tool_json.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::tools {

namespace {

namespace llm = aw::smlq_sfw::core::llm;
namespace tasks = aw::tpl::threading::tasks;
using nlohmann::json;

/* The range is stated here and enforced in the tool, never as a `maxLength` in the schema: the schema-to-grammar
   conversion can reject a request that carries one (docs/LLM.md § The reply contract). */
constexpr std::string_view kDescription = "Сохранить заметку в этом чате: текст 1–2000 символов.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "запомнить, сохранить, заметка";

constexpr std::string_view kParameters =
    R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"],"additionalProperties":false})";

constexpr std::array<std::string_view, 1> kAllowedKeys{"text"};

/* The store is the note's home, so the write comes first and the embedding second: a slow or dead embedding server
   costs the note its meaning and never the note, which is still found by keyword. */
class RememberNote final : public IToolProvider {
public:
    RememberNote(std::shared_ptr<core::IMemoryStore> memory, std::shared_ptr<llm::ILLMClient> llm)
        : memory_(std::move(memory)),
          llm_(std::move(llm)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::remember_note, core::ToolSpec{"remember_note", std::string{kDescription},
                                                               std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        auto argued = read_string(arguments, "text");
        if (!argued) co_return std::move(argued.error());
        auto text = std::move(*argued);
        const auto chars = code_points(text);
        if (chars == 0 || chars > core::kMaxNoteChars) {
            co_return refusal("a note is 1–" + std::to_string(core::kMaxNoteChars) + " characters and no more",
                              code_name(core::ErrorCode::note_text_invalid));
        }

        const auto trace = invocation.trace_id;
        auto stored = co_await memory_->save_note(trace, invocation.chat_id, text);
        if (!stored) {
            /* A bound the model can correct from is its result, not the call's failure; the text went nowhere, so no
               note is left half written either. */
            const auto code = stored.error().code;
            if (code == core::ErrorCode::note_text_invalid || code == core::ErrorCode::note_limit_reached) {
                co_return refusal(stored.error().message, code_name(code));
            }
            co_return std::unexpected(std::move(stored.error()));
        }

        auto embedded = co_await llm_->embed(llm::EmbeddingRequest{.trace_id = trace, .input = text});
        if (embedded) {
            auto attached =
                co_await memory_->save_note_embedding(trace, *stored, embedded->model, std::move(embedded->vector));
            if (!attached) {
                tel::Warn("tools: note embedding not stored trace_id={} code={}", trace, attached.error().code_name());
            }
        } else {
            tel::Warn("tools: note stored without an embedding trace_id={} code={}", trace,
                      embedded.error().code_name());
        }

        tel::Debug("tools: remember_note trace_id={} notes=1", trace);
        co_return core::ToolResult{"", json{{"stored", true}}.dump(), false};
    }

private:
    std::shared_ptr<core::IMemoryStore> memory_;
    std::shared_ptr<llm::ILLMClient> llm_;
};

} // namespace

std::unique_ptr<IToolProvider> make_remember_note_tool(std::shared_ptr<core::IMemoryStore> memory,
                                                       std::shared_ptr<core::llm::ILLMClient> llm) {
    return std::make_unique<RememberNote>(std::move(memory), std::move(llm));
}

} // namespace aw::smlq_sfw::tools
