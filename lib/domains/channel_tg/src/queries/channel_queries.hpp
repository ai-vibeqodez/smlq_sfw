/** @file channel_queries.hpp ChannelQueries — IChannelQueries over the session's request table, plus the receive
    thread's half that answers it */

/* Private to channel_tg. The guard is hand-written: llvm-header-guard derives guards from include/ paths, which a
   header outside include/ does not have. */
#ifndef CHANNEL_TG_SRC_QUERIES_CHANNEL_QUERIES_HPP
#define CHANNEL_TG_SRC_QUERIES_CHANNEL_QUERIES_HPP

#include "queries/pending_downloads.hpp"
#include "queries/pending_queries.hpp"
#include "requests/request_tracker.hpp"

#include "core/channel/queries.hpp"
#include "core/error.hpp"

#include <td/telegram/td_api.h>

#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::channel_tg {

/* How long a download may take: the 5 s request deadline is for a TDLib answer, and twenty megabytes over a slow link
   is not one. The bound is the wait for TDLib's completion update, not the transcription that follows. */
/* ponytail: 30 s is a fixed value — a media.* setting only if an operator must tune it. */
inline constexpr std::chrono::milliseconds kDownloadTimeout{30000};

/* One file's download priority in TDLib's 1-32 range: above a background sync, below nothing this build sends. */
inline constexpr std::int32_t kDownloadPriority = 16;

/* IChannelQueries as channel_tg answers it: every method is a coroutine that sends one TDLib request, waits for its
   answer in a PendingQueries slot and turns it into the chat-scoped DTOs of core/channel/queries.hpp. The class knows
   no channel: its send seam is a function the factory fills with the session's own send, and its clock is injected,
   so the deadlines are driven by a test rather than by sleeping.
   The receive thread's half is here too — settle(), reject(), expire() and close() — because the answer and the
   question are one mechanism: a request is registered by kind, and what arrives for its slot goes back to the
   coroutine that asked instead of being applied to the channel's state. */
class ChannelQueries final : public core::channel::IChannelQueries {
public:
    /* Registers `request` under the awaiting slot and sends it; false when the session cannot send it, which the
       query answers without waiting. */
    using send_fn = std::function<bool(RequestKind kind, const core::TraceId& trace_id, core::ChatId chat_id,
                                       std::uint64_t slot, td_api::object_ptr<td_api::Function> request)>;
    using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

    /* `slots` is the session's one table of waiting answers, shared with the owner-command half: the receive thread
       answers a slot without caring which half asked. `media_max_bytes` is the media cap this session downloads under:
       no smaller than either cap the inbound filter applies, read from one section, so a file the filter let in is not
       re-refused here by a different number. */
    ChannelQueries(send_fn send, clock_fn clock, std::uint64_t media_max_bytes, std::shared_ptr<PendingQueries> slots);

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
    list_chats(core::TraceId trace_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::vector<core::channel::HistoryMessage>, core::Error>>
    history_around(core::TraceId trace_id, core::ChatId chat_id, core::MessageId around_message_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::vector<core::channel::HistoryMessage>, core::Error>>
    search_messages(core::TraceId trace_id, core::ChatId chat_id, std::string query) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
    search_chats(core::TraceId trace_id, std::string query) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::AvailableReactions, core::Error>>
    available_reactions(core::TraceId trace_id, core::ChatId chat_id) override;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
    download_media(core::TraceId trace_id, core::FileId file_id) override;

    /* ----- the session's half: receive thread, or the thread that stops the channel ----- */

    /* One updateFile: a download this session is waiting for is answered with the path TDLib wrote it to, or failed
       when it stopped without the file. Nothing is logged here — the coroutine that asked logs once. */
    void on_file(const td_api::file& file);

    /* Every download past its deadline is answered: called once per receive iteration, on the injected clock. The slots
       are the session's and the channel expires them, because the owner-command half waits in the same table. */
    void expire(std::chrono::steady_clock::time_point now);

    /* The session is gone — stopped, or destroyed without a stop: no further request is sent and every waiting download
       is answered instead of left suspended. The shared slots are the channel's to fail, because both halves wait in
       them. Idempotent. */
    void close(std::string_view reason);

private:
    /* A coroutine never takes a reference parameter: the frame outlives the caller's stack, so the trace travels by
       value. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<PendingQueries::Answer>
    request(RequestKind kind, core::TraceId trace_id, core::ChatId chat_id,
            td_api::object_ptr<td_api::Function> function);

    /* The send seam, under the gate close() closes: the coroutine side runs on the pool and close() on the thread that
       stops the channel, so neither may call a transport the other has already dropped. */
    [[nodiscard]] bool send(RequestKind kind, const core::TraceId& trace_id, core::ChatId chat_id, std::uint64_t slot,
                            td_api::object_ptr<td_api::Function> function);

    /* One getChatHistory answer, cut to this chat and to `limit`; no log — the public method that asked logs once. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<
        std::expected<std::vector<core::channel::HistoryMessage>, core::Error>>
    history(RequestKind kind, core::TraceId trace_id, core::ChatId chat_id, core::MessageId from_message_id,
            std::int32_t offset, std::int32_t limit);

    /* One getChat, as the title and metadata of a chat a chat query reports; no log. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<core::channel::ChatInfo, core::Error>>
    chat_info(core::TraceId trace_id, core::ChatId chat_id);

    /* One getChat answer: what a chat reports and what it takes as reactions, read together because they are one
       request and one answer. No log. */
    struct ChatView {
        core::channel::ChatInfo info;
        core::channel::AvailableReactions reactions;
    };
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<ChatView, core::Error>>
    chat_view(core::TraceId trace_id, core::ChatId chat_id);

    /* The file at `path`, cut to the media cap, or the error that reading it failed; no log. Never returns the path or
       the bytes: the one Error line names neither. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::string, core::Error>>
    read_local(core::TraceId trace_id, std::string path) const;

    /* The ids as ChatInfo, at most `cap`, in the order Telegram returned them; no log. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::channel::ChatInfo>, core::Error>>
    chats_of(core::TraceId trace_id, std::span<const core::ChatId> ids, std::size_t cap);

    std::shared_ptr<PendingQueries> slots_;
    PendingDownloads downloads_;
    /* Guards transport_: read on every send, cleared once by close(). */
    mutable std::mutex gate_;
    send_fn transport_;
    clock_fn clock_;
    std::uint64_t media_max_bytes_;
};

} // namespace aw::smlq_sfw::channel_tg

#endif // CHANNEL_TG_SRC_QUERIES_CHANNEL_QUERIES_HPP
