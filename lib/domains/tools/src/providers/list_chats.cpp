/** @file list_chats.cpp list_chats — the main chat list, at most its cap, as the model reads it */

#include "providers/channel_tools.hpp"
#include "providers/tool_json.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::tools {

namespace {

namespace channel = aw::smlq_sfw::core::channel;
namespace tasks = aw::tpl::threading::tasks;

/* The description is the model's instruction and the range is stated there, never as a `maxLength` in the schema: the
   schema-to-grammar conversion can reject a request that carries one (docs/LLM.md § The reply contract). */
constexpr std::string_view kDescription = "До 50 чатов из главного списка: id, название, тип, непрочитанных.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never reads
   them. */
constexpr std::string_view kSearchText = "чаты, список, диалоги, переписки";

constexpr std::string_view kParameters = R"({"type":"object","properties":{}})";

class ListChats final : public IToolProvider {
public:
    explicit ListChats(std::shared_ptr<channel::IChannelQueries> queries)
        : queries_(std::move(queries)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::list_chats, core::ToolSpec{"list_chats", std::string{kDescription},
                                                            std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, {}); unknown) co_return *unknown;
        auto chats = co_await queries_->list_chats(invocation.trace_id);
        if (!chats) co_return std::unexpected(std::move(chats.error()));
        co_return core::ToolResult{"", chats_json(*chats), false};
    }

private:
    std::shared_ptr<channel::IChannelQueries> queries_;
};

} // namespace

std::unique_ptr<IToolProvider> make_list_chats_tool(std::shared_ptr<core::channel::IChannelQueries> queries) {
    return std::make_unique<ListChats>(std::move(queries));
}

} // namespace aw::smlq_sfw::tools
