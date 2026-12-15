/** @file queries.hpp IChannelQueries — the channel's read side, chat-scoped by contract, plus the parts a channel
    factory hands back */

#ifndef CORE_CHANNEL_QUERIES_HPP
#define CORE_CHANNEL_QUERIES_HPP

/* The channel's read side as a query on an injected interface: a tool that needs Telegram's history calls these
   coroutines, and never a TDLib function. `IChannel` stays lifecycle-only, so the composition root holds no channel
   it could drive around the bus, and the one path to Telegram's data is this seam (docs/DOMAIN_BOUNDARIES.md). Chat scope is a property of the contract rather than of each caller's discipline: the two message
   queries take the one chat they may read, and no query exists that would cross chats. The one read that is not a
   chat's is a file's bytes, bounded by the media cap rather than by a chat (download_media). */

#include "core/channel/ichannel.hpp"
#include "core/error.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::core {

/* The owner-command half, created with the same session (core/channel/management.hpp). Named here only as the third part
   a factory hands back, which is why it is a forward declaration: the read side does not use it. */
class IChannelManagement;

/* The confirmation checkpoint's narrow half, implemented beside the management half over the same gate and store. */
class IConfirmationCheckpoint;

namespace channel {

/* The bounds every answer respects, in the contract and not in each caller: a chat with ten thousand messages answers
   fifty, and a client asking for more gets fewer rather than an unbounded reply. */
inline constexpr std::size_t kMaxMessages = 50;      /* one search, and one side of history_around */
inline constexpr std::size_t kMaxChats = 50;         /* list_chats */
inline constexpr std::size_t kMaxSearchedChats = 20; /* search_chats: a title search answers fewer */

/* What Telegram says a chat is, reduced to the kinds this build can name; anything else is `unknown`. */
enum class ChatKind : std::uint8_t { unknown, private_chat, group, channel };

/* What a chat query may report: the identity, the title and the metadata a caller chooses a chat by. No message text
   — `list_chats` and `search_chats` answer about chats, and a preview of another chat's message would be exactly the
   leak the chat scope exists to prevent. */
struct ChatInfo {
    ChatId chat_id{};
    std::string title;
    ChatKind kind = ChatKind::unknown;
    std::uint32_t unread_count = 0;
};

/* One message of a history or search answer. `sender_user_id` is 0 when Telegram names a non-user sender, and `text`
   is empty for content this build cannot read as text — the message still marks its place in the history. */
struct HistoryMessage {
    MessageId message_id{};
    UserId sender_user_id{};
    Timestamp sent_at;
    bool is_outgoing = false;
    std::string text;
};

/* What a chat offers as reactions: `all` is Telegram's own set, otherwise exactly `emoji`. A chat TDLib could not
   describe in either form answers neither, which is the fail-closed reading — a reaction nobody confirmed the chat
   offers is refused rather than sent and left to fail at Telegram. */
struct AvailableReactions {
    bool all = false;
    std::vector<std::string> emoji;
};

/* The channel's read side. A failing query is a stable `ErrorCode` of this seam (`channel_query_fail` — TDLib
   refused it, the session is gone, or the implementation's own deadline passed), logged once before it is returned;
   a coroutine therefore always completes, even when TDLib never answers. */
class IChannelQueries {
public:
    IChannelQueries() = default;
    virtual ~IChannelQueries() = default;
    IChannelQueries(const IChannelQueries&) = delete;
    IChannelQueries& operator=(const IChannelQueries&) = delete;

    /* The main chat list as of now, at most kMaxChats, in Telegram's order. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<ChatInfo>, Error>>
    list_chats(TraceId trace_id) = 0;

    /* Up to kMaxMessages messages before and after `around_message_id`, oldest first — that chat's only. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<HistoryMessage>, Error>>
    history_around(TraceId trace_id, ChatId chat_id, MessageId around_message_id) = 0;

    /* Up to kMaxMessages messages of `chat_id` matching `query`, newest first — that chat's only. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<HistoryMessage>, Error>>
    search_messages(TraceId trace_id, ChatId chat_id, std::string query) = 0;

    /* Up to kMaxSearchedChats chats whose title or username matches `query`: titles and metadata, never a message. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<ChatInfo>, Error>>
    search_chats(TraceId trace_id, std::string query) = 0;

    /* What `chat_id` offers as reactions, so a caller that is about to publish one can refuse what the chat does not
       take instead of telling the model it happened. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<AvailableReactions, Error>>
    available_reactions(TraceId trace_id, ChatId chat_id) = 0;

    /* The bytes of one file Telegram holds, as opaque data — never text, never a path, never logged. The caller names
       the file by Telegram's own handle and gets at most the media cap of it: a file the session reports bigger than
       that cap is refused before it is downloaded, and the bytes that arrive are cut to it. This is the one read that
       is not chat-scoped, because a file id is not a chat — what a caller may point it at is its own responsibility,
       and the only ids this build hands out are an attachment's. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::string, Error>>
    download_media(TraceId trace_id, FileId file_id) = 0;
};

/* What a channel factory hands back: the lifecycle half, the read side and the owner-command half, created together
   because they share one client, one receive thread and one request table. `channel` owns that session; `queries` and
   `management` are shared because the caller holding one may outlive the channel — after the channel is gone they answer
   an error rather than reaching it — and each is empty only for a channel that has no such half, which a test's fake may
   and which the owner-command half is while this build has no command surface to drive it. */
struct ChannelParts {
    ChannelParts() = default;
    ChannelParts(std::unique_ptr<IChannel> channel_part, std::shared_ptr<IChannelQueries> queries_part,
                 std::shared_ptr<IChannelManagement> management_part,
                 std::shared_ptr<IConfirmationCheckpoint> confirmations_part = {})
        : channel(std::move(channel_part)),
          queries(std::move(queries_part)),
          management(std::move(management_part)),
          confirmations(std::move(confirmations_part)) {}

    std::unique_ptr<IChannel> channel;
    std::shared_ptr<IChannelQueries> queries;
    std::shared_ptr<IChannelManagement> management;
    std::shared_ptr<IConfirmationCheckpoint> confirmations;
};

} // namespace channel
} // namespace aw::smlq_sfw::core

#endif // CORE_CHANNEL_QUERIES_HPP
