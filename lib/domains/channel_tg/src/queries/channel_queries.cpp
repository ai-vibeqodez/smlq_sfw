/** @file channel_queries.cpp The chat-scoped queries: one TDLib request each, awaited in a pending slot, cut to bound
    and chat, and turned into core DTOs; a failure is one log line and one channel_query_fail */

#include "queries/channel_queries.hpp"

#include "queries/chat_meta.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::channel_tg {

namespace {

namespace tasks = aw::tpl::threading::tasks;
namespace channel = aw::smlq_sfw::core::channel;

constexpr core::ErrorCode kFailed = core::ErrorCode::channel_query_fail;

/* The one type an answer is read as: a request has a returning type of its own, and anything else is a protocol
   surprise the query refuses rather than casts. */
template <typename Result>
[[nodiscard]] const Result* as_result(const td_api::Object& object) {
    if (object.get_id() != Result::ID) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
    return &static_cast<const Result&>(object);
}

/* One failed query, and its one log line: the trace, the query and the code, never the query text or a message. */
[[nodiscard]] std::unexpected<core::Error> failed(RequestKind kind, core::Error error) {
    tel::Error("channel_tg: query failed trace_id={} query={} error_code={} ({}): {}", error.trace_id,
               request_name(kind), static_cast<int>(error.code), error.code_name(), error.message);
    return std::unexpected(std::move(error));
}

[[nodiscard]] core::Error shape_error(RequestKind kind, const core::TraceId& trace_id, const td_api::Object& object,
                                      std::int32_t expected) {
    return core::Error{
        kFailed,
        fmt::format("{} answered with result_id={} instead of {}", request_name(kind), object.get_id(), expected),
        trace_id};
}

/* Telegram's own size of a file, in bytes: `size_` when it knows it, `expected_size_` when it only estimates one. 0
   means neither, which a cap check reads as "no bound to refuse" — the read of the downloaded file bounds it then. */
[[nodiscard]] std::uint64_t file_bytes(const td_api::file& file) {
    const auto size = file.size_ != 0 ? file.size_ : file.expected_size_;
    return size > 0 ? static_cast<std::uint64_t>(size) : 0U;
}

/* One message as a query reports it: its place in the chat, the user who sent it when Telegram names one, and its text
   when the content is text — a message this build cannot read still marks its place with an empty text. */
[[nodiscard]] channel::HistoryMessage history_of(const td_api::message& msg) {
    channel::HistoryMessage out;
    out.message_id = msg.id_;
    if (msg.sender_id_ != nullptr && msg.sender_id_->get_id() == td_api::messageSenderUser::ID) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
        out.sender_user_id = static_cast<const td_api::messageSenderUser&>(*msg.sender_id_).user_id_;
    }
    out.sent_at = std::chrono::sys_seconds{std::chrono::seconds{msg.date_}};
    out.is_outgoing = msg.is_outgoing_;
    if (msg.content_ != nullptr && msg.content_->get_id() == td_api::messageText::ID) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
        const auto& content = static_cast<const td_api::messageText&>(*msg.content_);
        if (content.text_ != nullptr) out.text = content.text_->text_;
    }
    return out;
}

/* The messages of one answer, cut to `chat_id` and to `cap`: TDLib was asked about one chat, and a result naming
   another one is dropped rather than handed on — the scope is enforced on the answer as well as on the request. */
[[nodiscard]] std::vector<channel::HistoryMessage>
messages_of(const std::vector<td_api::object_ptr<td_api::message>>& in, core::ChatId chat_id, std::size_t cap) {
    std::vector<channel::HistoryMessage> out;
    out.reserve(std::min(in.size(), cap));
    for (const auto& msg : in) {
        if (out.size() >= cap) break;
        if (msg == nullptr || msg->chat_id_ != chat_id) continue;
        out.push_back(history_of(*msg));
    }
    return out;
}

} // namespace

ChannelQueries::ChannelQueries(send_fn send, clock_fn clock, std::uint64_t media_max_bytes,
                               std::shared_ptr<PendingQueries> slots, std::shared_ptr<PendingDownloads> downloads)
    : slots_(std::move(slots)),
      downloads_(std::move(downloads)),
      transport_(std::move(send)),
      clock_(std::move(clock)),
      media_max_bytes_(media_max_bytes) {}

/* ----- the queries ----- */

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>>
ChannelQueries::list_chats(core::TraceId trace_id) {
    auto answer =
        co_await request(RequestKind::list_chats, trace_id, 0,
                         td_api::make_object<td_api::getChats>(td_api::make_object<td_api::chatListMain>(),
                                                               static_cast<std::int32_t>(channel::kMaxChats)));
    if (!answer) co_return failed(RequestKind::list_chats, std::move(answer.error()));
    const auto* ids = as_result<td_api::chats>(**answer);
    if (ids == nullptr)
        co_return failed(RequestKind::list_chats,
                         shape_error(RequestKind::list_chats, trace_id, **answer, td_api::chats::ID));
    co_return co_await chats_of(trace_id, ids->chat_ids_, channel::kMaxChats);
}

tasks::Task<std::expected<std::vector<channel::HistoryMessage>, core::Error>>
ChannelQueries::history_around(core::TraceId trace_id, core::ChatId chat_id, core::MessageId around_message_id) {
    constexpr auto kSide = static_cast<std::int32_t>(channel::kMaxMessages);
    /* Two requests: TDLib's history walks backwards from an id, so the older half is the anchor and everything before
       it, and the newer half starts at the anchor with a negative offset. Both report `around_message_id`, which the
       merge keeps once. */
    auto older = co_await history(RequestKind::chat_history, trace_id, chat_id, around_message_id, 0, kSide + 1);
    if (!older) co_return failed(RequestKind::chat_history, std::move(older.error()));
    auto newer = co_await history(RequestKind::chat_history, trace_id, chat_id, around_message_id, -kSide, kSide + 1);
    if (!newer) co_return failed(RequestKind::chat_history, std::move(newer.error()));

    std::vector<channel::HistoryMessage> messages;
    messages.reserve(older->size() + newer->size());
    std::ranges::move(*older, std::back_inserter(messages));
    std::ranges::move(*newer, std::back_inserter(messages));
    /* Telegram's ids grow with the conversation, so sorting by id is sorting by time — and the model reads a history
       in the order it happened. */
    std::ranges::sort(messages, {}, &channel::HistoryMessage::message_id);
    const auto duplicates = std::ranges::unique(messages, {}, &channel::HistoryMessage::message_id);
    messages.erase(duplicates.begin(), duplicates.end());
    co_return messages;
}

tasks::Task<std::expected<std::vector<channel::HistoryMessage>, core::Error>>
ChannelQueries::search_messages(core::TraceId trace_id, core::ChatId chat_id, std::string query) {
    auto answer = co_await request(
        RequestKind::search_messages, trace_id, chat_id,
        td_api::make_object<td_api::searchChatMessages>(chat_id, nullptr, query, nullptr, 0, 0,
                                                        static_cast<std::int32_t>(channel::kMaxMessages), nullptr));
    if (!answer) co_return failed(RequestKind::search_messages, std::move(answer.error()));
    const auto* found = as_result<td_api::foundChatMessages>(**answer);
    if (found == nullptr)
        co_return failed(RequestKind::search_messages,
                         shape_error(RequestKind::search_messages, trace_id, **answer, td_api::foundChatMessages::ID));
    co_return messages_of(found->messages_, chat_id, channel::kMaxMessages);
}

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>>
ChannelQueries::search_chats(core::TraceId trace_id, std::string query) {
    auto answer = co_await request(RequestKind::search_chats, trace_id, 0,
                                   td_api::make_object<td_api::searchChats>(
                                       query, nullptr, static_cast<std::int32_t>(channel::kMaxSearchedChats)));
    if (!answer) co_return failed(RequestKind::search_chats, std::move(answer.error()));
    const auto* ids = as_result<td_api::chats>(**answer);
    if (ids == nullptr)
        co_return failed(RequestKind::search_chats,
                         shape_error(RequestKind::search_chats, trace_id, **answer, td_api::chats::ID));
    co_return co_await chats_of(trace_id, ids->chat_ids_, channel::kMaxSearchedChats);
}

tasks::Task<std::expected<channel::AvailableReactions, core::Error>>
ChannelQueries::available_reactions(core::TraceId trace_id, core::ChatId chat_id) {
    auto view = co_await chat_view(trace_id, chat_id);
    if (!view) co_return failed(RequestKind::chat_info, std::move(view.error()));
    co_return std::move(view->reactions);
}

tasks::Task<std::expected<std::string, core::Error>> ChannelQueries::download_media(core::TraceId trace_id,
                                                                                    core::FileId file_id) {
    /* The metadata first: TDLib's own size is what decides whether this is a download at all, and asking for the file
       would start one above the cap. */
    auto meta = co_await request(RequestKind::file_info, trace_id, 0, td_api::make_object<td_api::getFile>(file_id));
    if (!meta) co_return failed(RequestKind::file_info, std::move(meta.error()));
    const auto* info = as_result<td_api::file>(**meta);
    if (info == nullptr) {
        co_return failed(RequestKind::file_info,
                         shape_error(RequestKind::file_info, trace_id, **meta, td_api::file::ID));
    }
    if (const auto bytes = file_bytes(*info); bytes > media_max_bytes_) {
        co_return failed(RequestKind::file_info,
                         core::Error{core::ErrorCode::media_too_large,
                                     fmt::format("file_id={} is {} bytes, over the {}-byte media cap", file_id, bytes,
                                                 media_max_bytes_),
                                     trace_id});
    }

    /* The slot exists before the download is asked for, so a completion that beats the suspension is stored in it
       rather than lost. */
    auto wait = downloads_->open(file_id, trace_id, clock_() + kDownloadTimeout);
    auto started = co_await request(RequestKind::download, trace_id, 0,
                                    td_api::make_object<td_api::downloadFile>(file_id, kTransferPriority, 0, 0, false));
    if (!started) {
        downloads_->drop(wait);
        co_return failed(RequestKind::download, std::move(started.error()));
    }
    const auto* file = as_result<td_api::file>(**started);
    if (file == nullptr) {
        downloads_->drop(wait);
        co_return failed(RequestKind::download,
                         shape_error(RequestKind::download, trace_id, **started, td_api::file::ID));
    }
    std::string path;
    if (file->local_ != nullptr && file->local_->is_downloading_completed_ && !file->local_->path_.empty()) {
        /* Already in TDLib's cache: there is nothing to wait for. */
        downloads_->drop(wait);
        path = file->local_->path_;
    } else {
        auto completed = co_await wait;
        if (!completed) co_return failed(RequestKind::download, std::move(completed.error()));
        path = std::move(*completed);
    }

    auto bytes = co_await read_local(trace_id, path);
    if (!bytes) co_return std::unexpected(std::move(bytes.error()));
    /* Neither the file's path nor Telegram's handle is ever a log line: the handle addresses one file of one session,
       so the trace is what finds this download and the size says it arrived. */
    tel::Debug("channel_tg: downloaded trace_id={} bytes={}", trace_id, bytes->size());
    co_return bytes;
}

/* The path comes by value: a coroutine's frame outlives its caller, so a reference parameter would outlive the file
   name it points at. */
tasks::Task<std::expected<std::string, core::Error>> ChannelQueries::read_local(core::TraceId trace_id,
                                                                                std::string path) const {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        co_return failed(RequestKind::download,
                         core::Error{core::ErrorCode::media_download_fail,
                                     fmt::format("downloaded file is unreadable: {}", ec.message()), trace_id});
    }
    /* The file on disk is the second bound: TDLib reported its size before the download, and the bytes are cut to the
       cap here as well, so a wrong metadata answer cannot make this return more than the cap. */
    if (size > media_max_bytes_) {
        co_return failed(
            RequestKind::download,
            core::Error{core::ErrorCode::media_too_large,
                        fmt::format("downloaded file is {} bytes, over the {}-byte media cap", size, media_max_bytes_),
                        trace_id});
    }
    std::ifstream in(path, std::ios::binary);
    std::string bytes(size, '\0');
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size))) {
        co_return failed(RequestKind::download, core::Error{core::ErrorCode::media_download_fail,
                                                            "downloaded file could not be read whole", trace_id});
    }
    co_return bytes;
}

/* ----- the request and its parts ----- */

tasks::Task<PendingQueries::Answer> ChannelQueries::request(RequestKind kind, core::TraceId trace_id,
                                                            core::ChatId chat_id,
                                                            td_api::object_ptr<td_api::Function> function) {
    /* The slot exists before the request is sent, so an answer that beats the suspension is stored rather than seen as
       an answer to nothing. */
    auto wait = slots_->open(kind, trace_id, clock_() + kAnswerTimeout);
    const auto slot = wait.id();
    if (!send(kind, trace_id, chat_id, slot, std::move(function))) {
        slots_->drop(slot);
        co_return std::unexpected(
            core::Error{kFailed, fmt::format("{} was not sent — no live session", request_name(kind)), trace_id});
    }
    co_return co_await wait;
}

tasks::Task<std::expected<std::vector<channel::HistoryMessage>, core::Error>>
ChannelQueries::history(RequestKind kind, core::TraceId trace_id, core::ChatId chat_id, core::MessageId from_message_id,
                        std::int32_t offset, std::int32_t limit) {
    auto answer =
        co_await request(kind, trace_id, chat_id,
                         td_api::make_object<td_api::getChatHistory>(chat_id, from_message_id, offset, limit, false));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    const auto* messages = as_result<td_api::messages>(**answer);
    if (messages == nullptr) {
        co_return std::unexpected(shape_error(kind, trace_id, **answer, td_api::messages::ID));
    }
    co_return messages_of(messages->messages_, chat_id, static_cast<std::size_t>(limit));
}

tasks::Task<std::expected<channel::ChatInfo, core::Error>> ChannelQueries::chat_info(core::TraceId trace_id,
                                                                                     core::ChatId chat_id) {
    auto view = co_await chat_view(trace_id, chat_id);
    if (!view) co_return std::unexpected(std::move(view.error()));
    co_return std::move(view->info);
}

tasks::Task<std::expected<ChannelQueries::ChatView, core::Error>> ChannelQueries::chat_view(core::TraceId trace_id,
                                                                                            core::ChatId chat_id) {
    auto answer =
        co_await request(RequestKind::chat_info, trace_id, chat_id, td_api::make_object<td_api::getChat>(chat_id));
    if (!answer) co_return std::unexpected(std::move(answer.error()));
    const auto* chat = as_result<td_api::chat>(**answer);
    if (chat == nullptr)
        co_return std::unexpected(shape_error(RequestKind::chat_info, trace_id, **answer, td_api::chat::ID));
    if (chat->id_ != chat_id) {
        co_return std::unexpected(core::Error{
            kFailed, fmt::format("getChat answered chat_id={} for chat_id={}", chat->id_, chat_id), trace_id});
    }
    co_return ChatView{chat_info_of(*chat), reactions_of(*chat)};
}

tasks::Task<std::expected<std::vector<channel::ChatInfo>, core::Error>>
ChannelQueries::chats_of(core::TraceId trace_id, std::span<const core::ChatId> ids, std::size_t cap) {
    std::vector<channel::ChatInfo> chats;
    chats.reserve(std::min(ids.size(), cap));
    for (const auto chat_id : ids) {
        if (chats.size() >= cap) break;
        auto info = co_await chat_info(trace_id, chat_id);
        if (!info) co_return std::unexpected(std::move(info.error()));
        chats.push_back(std::move(*info));
    }
    co_return chats;
}

/* ----- the session's half ----- */

bool ChannelQueries::send(RequestKind kind, const core::TraceId& trace_id, core::ChatId chat_id, std::uint64_t slot,
                          td_api::object_ptr<td_api::Function> function) {
    std::scoped_lock lock(gate_);
    if (!transport_) return false;
    return transport_(kind, trace_id, chat_id, slot, std::move(function));
}

void ChannelQueries::on_file(const td_api::file& file) {
    if (file.local_ == nullptr) return;
    downloads_->on_file(file.id_, file.local_->is_downloading_active_, file.local_->is_downloading_completed_,
                        file.local_->path_);
}

void ChannelQueries::expire(std::chrono::steady_clock::time_point now) {
    downloads_->expire(now);
}

void ChannelQueries::close(std::string_view reason) {
    {
        std::scoped_lock lock(gate_);
        transport_ = nullptr;
    }
    downloads_->fail_all(core::ErrorCode::media_download_fail, reason);
}

} // namespace aw::smlq_sfw::channel_tg
