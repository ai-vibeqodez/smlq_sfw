/** @file view_messages_around.cpp view_messages_around — the history around the turn's own message, that chat's only */

#include "providers/channel_tools.hpp"
#include "providers/tool_json.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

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

constexpr std::string_view kDescription =
    "До 50 сообщений этого чата до и после текущего сообщения: id, автор, дата, текст.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never reads
   them. */
constexpr std::string_view kSearchText = "сообщения, переписка, контекст, вокруг";

constexpr std::string_view kParameters = R"({"type":"object","properties":{}})";

/* The history around a message, and never a search: the anchor is the message the turn answers, so the tool takes no
   argument a model could point at another chat's message. A proactive turn answers none, and a window around nothing
   is refused rather than answered as an arbitrary slice of the chat. */
class ViewMessagesAround final : public IToolProvider {
public:
    explicit ViewMessagesAround(std::shared_ptr<channel::IChannelQueries> queries)
        : queries_(std::move(queries)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {
            {core::ToolName::view_messages_around, core::ToolSpec{"view_messages_around", std::string{kDescription},
                                                                  std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, {}); unknown) co_return *unknown;
        if (invocation.message_id == 0) {
            co_return refusal("this turn answers no message, so there is no window to read around",
                              code_name(core::ErrorCode::tool_unavailable));
        }
        auto messages =
            co_await queries_->history_around(invocation.trace_id, invocation.chat_id, invocation.message_id);
        if (!messages) co_return std::unexpected(std::move(messages.error()));
        co_return core::ToolResult{"", messages_json(*messages), false};
    }

private:
    std::shared_ptr<channel::IChannelQueries> queries_;
};

} // namespace

std::unique_ptr<IToolProvider> make_view_messages_around_tool(std::shared_ptr<core::channel::IChannelQueries> queries) {
    return std::make_unique<ViewMessagesAround>(std::move(queries));
}

} // namespace aw::smlq_sfw::tools
