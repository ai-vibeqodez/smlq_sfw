/** @file react_with_emoji.cpp react_with_emoji — one reaction on the turn's own message, from a fixed allowlist */

#include "providers/channel_tools.hpp"
#include "providers/tool_json.hpp"

#include "core/events/messaging.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace aw::smlq_sfw::tools {

namespace {

namespace channel = aw::smlq_sfw::core::channel;
namespace tasks = aw::tpl::threading::tasks;
using nlohmann::json;

/* The expressions this build offers, and the only ones it sends. An allowlist rather than free text: a reaction is a
   five-character sentiment the chat will see, so the vocabulary is chosen here and not by the model — the same list
   the spec's `enum` carries. */
constexpr std::array<std::string_view, 8> kEmoji{"👍", "❤", "😂", "🔥", "🎉", "😮", "😢", "🙏"};

/* Telegram's variation selector, U+FE0F: the same emoji arrives written with it or without, so both the argument and
   the list are compared without it. */
constexpr std::string_view kVariationSelector = "\xEF\xB8\x8F";

constexpr std::string_view kDescription =
    "Поставить одну реакцию на текущее сообщение: эмодзи из списка, если этот чат её принимает.";

/* The tags a retrieval lookup embeds — the words a request is likely to use for this action; the model never
   reads them. */
constexpr std::string_view kSearchText = "реакция, эмодзи, смайлик";

constexpr std::string_view kParameters =
    R"({"type":"object","properties":{"emoji":{"type":"string","enum":["👍","❤","😂","🔥","🎉","😮","😢","🙏"]}},"required":["emoji"]})";

constexpr std::array<std::string_view, 1> kAllowedKeys{"emoji"};

[[nodiscard]] std::string without_selector(std::string text) {
    while (true) {
        const auto at = text.find(kVariationSelector);
        if (at == std::string::npos) return text;
        text.erase(at, kVariationSelector.size());
    }
}

/* The one state-changing v1 tool: it asks what the chat takes as reactions, refuses what the chat does not offer, and
   only then publishes the command. The tool itself touches no TDLib state — the channel is the command's one executor
   — so "a tool acts where its message was" is what the invocation already guarantees (RULE-ACCESS-09). */
class ReactWithEmoji final : public IToolProvider {
public:
    ReactWithEmoji(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<channel::IChannelQueries> queries)
        : bus_(std::move(bus)),
          queries_(std::move(queries)) {}

    [[nodiscard]] std::vector<CatalogEntry> tools() const override {
        return {{core::ToolName::react_with_emoji, core::ToolSpec{"react_with_emoji", std::string{kDescription},
                                                                  std::string{kParameters}, std::string{kSearchText}}}};
    }

    [[nodiscard]] tasks::Task<std::expected<core::ToolResult, core::Error>>
    execute(core::ToolInvocation invocation, nlohmann::json arguments, aw::tpl::threading::CancellationToken) override {
        if (const auto unknown = reject_unknown_keys(arguments, kAllowedKeys); unknown) co_return *unknown;
        auto argued = read_string(arguments, "emoji");
        if (!argued) co_return std::move(argued.error());
        const auto emoji = without_selector(std::move(*argued));
        if (std::ranges::find(kEmoji, emoji) == kEmoji.end()) {
            co_return refusal("that emoji is not one this bot reacts with",
                              code_name(core::ErrorCode::tool_arguments_invalid));
        }
        if (invocation.message_id == 0) {
            co_return refusal("this turn answers no message, so there is nothing to react to",
                              code_name(core::ErrorCode::tool_unavailable));
        }
        auto offered = co_await queries_->available_reactions(invocation.trace_id, invocation.chat_id);
        if (!offered) co_return std::unexpected(std::move(offered.error()));
        /* A chat that lists its reactions and not this one refuses the reaction here, as result text — the model reads
           it, corrects itself and never has the bot claim a reaction Telegram did not take. */
        if (!offered->all && std::ranges::find(offered->emoji, emoji) == offered->emoji.end()) {
            co_return refusal("this chat does not offer that reaction", code_name(core::ErrorCode::tool_unavailable));
        }
        bus_->publish(
            channel::SetReactionCommand{invocation.trace_id, invocation.chat_id, invocation.message_id, emoji});
        co_return core::ToolResult{"", json{{"ok", true}, {"emoji", emoji}}.dump(), false};
    }

private:
    std::shared_ptr<aw::tobus::IEventBus> bus_;
    std::shared_ptr<channel::IChannelQueries> queries_;
};

} // namespace

std::unique_ptr<IToolProvider> make_reaction_tool(std::shared_ptr<aw::tobus::IEventBus> bus,
                                                  std::shared_ptr<core::channel::IChannelQueries> queries) {
    return std::make_unique<ReactWithEmoji>(std::move(bus), std::move(queries));
}

} // namespace aw::smlq_sfw::tools
