/** @file search_messages.cpp search_messages — a text search inside the triggering chat, at most its cap */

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

constexpr std::string_view kDescription = "Поиск до 50 сообщений в этом чате по тексту: id, автор, дата, текст.";

constexpr std::string_view kParameters =
    R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"]})";

constexpr std::array<std::string_view, 1> kAllowedKeys{"query"};

/* The chat is the turn's own: it travels from the invocation, never from an argument, so a search of another chat is
   not a rule this tool has to enforce — it is a call it cannot express. */
/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "поиск, текст, найти, вспомнить";

class SearchMessages final : public IToolProvider {
public:
    explicit SearchMessages(std::shared_ptr<channel::IChannelQueries> queries)
        : queries_(std::move(queries)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::search_messages, core::ToolSpec{"search_messages", std::string{kDescription},
                                                                 std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        auto query = read_string(arguments, "query");
        if (!query) co_return std::move(query.error());
        auto messages = co_await queries_->search_messages(invocation.trace_id, invocation.chat_id, std::move(*query));
        if (!messages) co_return std::unexpected(std::move(messages.error()));
        co_return core::ToolResult{"", messages_json(*messages), false};
    }

private:
    std::shared_ptr<channel::IChannelQueries> queries_;
};

} // namespace

std::unique_ptr<IToolProvider> make_search_messages_tool(std::shared_ptr<core::channel::IChannelQueries> queries) {
    return std::make_unique<SearchMessages>(std::move(queries));
}

} // namespace aw::smlq_sfw::tools
