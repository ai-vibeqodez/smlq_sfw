/** @file search_chats.cpp search_chats — a search over chat titles, at most its cap, and never a message */

#include "providers/channel_tools.hpp"
#include "providers/tool_json.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <array>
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

constexpr std::string_view kDescription = "Поиск до 20 чатов по названию или username: id, название, тип.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "найти, чат, название, контакт";

constexpr std::string_view kParameters =
    R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"]})";

constexpr std::array<std::string_view, 1> kAllowedKeys{"query"};

/* The one read that names chats other than the triggering chat — titles and metadata only, which is what makes it
   safe: `ChatInfo` carries no message, so "where was that said" is answered by a chat id the model must then read
   through a chat-scoped tool. */
class SearchChats final : public IToolProvider {
public:
    explicit SearchChats(std::shared_ptr<channel::IChannelQueries> queries)
        : queries_(std::move(queries)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::search_chats, core::ToolSpec{"search_chats", std::string{kDescription},
                                                              std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        auto query = read_string(arguments, "query");
        if (!query) co_return std::move(query.error());
        auto chats = co_await queries_->search_chats(invocation.trace_id, std::move(*query));
        if (!chats) co_return std::unexpected(std::move(chats.error()));
        co_return core::ToolResult{"", chats_json(*chats), false};
    }

private:
    std::shared_ptr<channel::IChannelQueries> queries_;
};

} // namespace

std::unique_ptr<IToolProvider> make_search_chats_tool(std::shared_ptr<core::channel::IChannelQueries> queries) {
    return std::make_unique<SearchChats>(std::move(queries));
}

} // namespace aw::smlq_sfw::tools
