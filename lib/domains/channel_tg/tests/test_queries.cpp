/** @file test_queries.cpp The channel's read side: chat scope, the contract's bounds, the empty answer and the one
    failure line — driven through the real receive loop and the fake TDLib */

/* The channel's queries of core::channel::IChannelQueries. TDLib is scripted by the fake client, so what these cases pin is
   what the channel asked, what it did with the answer, and what a caller sees: the DTOs of a chat-scoped read, never a
   TDLib object and never another chat's message. */

#include "queries/channel_queries.hpp"

#include "fixtures/fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/common.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace td_api = td::td_api;
namespace core = aw::smlq_sfw::core;
namespace ctg = aw::smlq_sfw::channel_tg;

namespace {

/* The fixture's names, as declarations: a using-directive is not allowed, and the header's namespace keeps them out of
   every other includer. */
using aw::smlq_sfw::core::ErrorCode;
using aw::smlq_sfw::core::TraceId;
using channel_tg_test::Fixture;
using channel_tg_test::kChat;
using channel_tg_test::kFriend;
using channel_tg_test::kHusband;
using channel_tg_test::kSelf;
using channel_tg_test::kServerTime;
using channel_tg_test::kWait;
using channel_tg_test::LogCapture;

/* The trace every case drives its query under: a fresh string per use, so nothing is initialised at static time. */
TraceId trace_id() {
    return TraceId{"0123456789abcdef"};
}

/* A chat as getChat answers: what a chat query reports is built from exactly this. */
td_api::object_ptr<td_api::chat> make_chat(std::int64_t id, std::string title,
                                           td_api::object_ptr<td_api::ChatType> type = nullptr,
                                           std::int32_t unread = 0) {
    auto chat = td_api::make_object<td_api::chat>();
    chat->id_ = id;
    chat->title_ = std::move(title);
    chat->type_ = type != nullptr ? std::move(type) : td_api::make_object<td_api::chatTypePrivate>(kHusband);
    chat->unread_count_ = unread;
    return chat;
}

td_api::object_ptr<td_api::message> make_history_message(std::int64_t chat, std::int64_t id, std::int64_t sender,
                                                         std::string text, bool outgoing = false) {
    auto message = td_api::make_object<td_api::message>();
    message->id_ = id;
    message->chat_id_ = chat;
    message->is_outgoing_ = outgoing;
    message->date_ = kServerTime;
    message->sender_id_ = td_api::make_object<td_api::messageSenderUser>(sender);
    auto content = td_api::make_object<td_api::messageText>();
    content->text_ = td_api::make_object<td_api::formattedText>();
    content->text_->text_ = std::move(text);
    message->content_ = std::move(content);
    return message;
}

/* A file as TDLib describes it: the size it knows, and its local copy in either state. */
td_api::object_ptr<td_api::file> make_file(std::int32_t id, std::int64_t size, std::string path = {},
                                           bool completed = false) {
    auto file = td_api::make_object<td_api::file>();
    file->id_ = id;
    file->size_ = size;
    file->expected_size_ = size;
    file->local_ = td_api::make_object<td_api::localFile>(std::move(path), true, false, !completed, completed, 0,
                                                          completed ? size : 0, completed ? size : 0);
    file->remote_ = td_api::make_object<td_api::remoteFile>("remote", "unique", false, true, size);
    return file;
}

/* A file on disk with this content, so the bytes a download answers are real ones. */
std::filesystem::path write_temp(const std::string& name, const std::string& content) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path, std::ios::binary) << content;
    return path;
}

td_api::object_ptr<td_api::chats> make_chats(std::vector<std::int64_t> ids) {
    return td_api::make_object<td_api::chats>(static_cast<std::int32_t>(ids.size()), std::move(ids));
}

td_api::object_ptr<td_api::messages> make_messages(std::vector<td_api::object_ptr<td_api::message>> messages) {
    return td_api::make_object<td_api::messages>(static_cast<std::int32_t>(messages.size()), std::move(messages));
}

td_api::object_ptr<td_api::foundChatMessages> make_found(std::vector<td_api::object_ptr<td_api::message>> messages) {
    return td_api::make_object<td_api::foundChatMessages>(static_cast<std::int32_t>(messages.size()),
                                                          std::move(messages), 0);
}

} // namespace

TEST_CASE("queries: list_chats answers titles and metadata, in Telegram's order",
          "[channel_tg][queries][RULE-ACCESS-09]") {
    Fixture f;
    auto pending = f.queries->list_chats(trace_id());
    /* The coroutine starts on the pool, so the request exists before the answer can be scripted. The list carries ids
       only, so a title costs one getChat per chat — in the order the list gave them. */
    REQUIRE(f.td->wait_for_function(td_api::getChats::ID, kWait));
    f.td->respond<td_api::getChats>(make_chats({kChat, 501}));
    REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait, 1));
    f.td->respond<td_api::getChat>(
        make_chat(kChat, "Husband", td_api::make_object<td_api::chatTypePrivate>(kHusband), 3));
    REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait, 2));
    f.td->respond<td_api::getChat>(make_chat(501, "Friends", td_api::make_object<td_api::chatTypeBasicGroup>(7)));

    const auto answer = pending.result();
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == 2);
    CHECK(answer->at(0).chat_id == kChat);
    CHECK(answer->at(0).title == "Husband");
    CHECK(answer->at(0).kind == core::channel::ChatKind::private_chat);
    CHECK(answer->at(0).unread_count == 3);
    CHECK(answer->at(1).chat_id == 501);
    CHECK(answer->at(1).kind == core::channel::ChatKind::group);
    /* The main list and the contract's own bound, not a caller's number. */
    REQUIRE(f.td->with_request<td_api::getChats>([](const td_api::getChats& request) {
        return request.chat_list_ != nullptr && request.chat_list_->get_id() == td_api::chatListMain::ID &&
               std::cmp_equal(request.limit_, core::channel::kMaxChats);
    }));
}

TEST_CASE("queries: search_chats caps at 20 chats and asks for no more", "[channel_tg][queries][RULE-ACCESS-09]") {
    Fixture f;
    std::vector<std::int64_t> ids;
    ids.reserve(25);
    for (std::int64_t i = 0; i < 25; ++i)
        ids.push_back(900 + i);

    auto pending = f.queries->search_chats(trace_id(), "friends");
    REQUIRE(f.td->wait_for_function(td_api::searchChats::ID, kWait));
    f.td->respond<td_api::searchChats>(make_chats(ids));
    for (std::size_t i = 0; i < core::channel::kMaxSearchedChats; ++i) {
        REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait, i + 1));
        f.td->respond<td_api::getChat>(make_chat(ids.at(i), "title"));
    }

    const auto answer = pending.result();
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == core::channel::kMaxSearchedChats);
    /* The bound is the walk's, not only the request's: the sixth id of the answer was never looked up. */
    CHECK(f.count_sent(td_api::getChat::ID) == core::channel::kMaxSearchedChats);
    REQUIRE(f.td->with_request<td_api::searchChats>([](const td_api::searchChats& request) {
        return request.query_ == "friends" && std::cmp_equal(request.limit_, core::channel::kMaxSearchedChats);
    }));
}

TEST_CASE("queries: history_around reads the triggering chat only, and answers oldest first",
          "[channel_tg][queries][RULE-ACCESS-09]") {
    Fixture f;
    auto pending = f.queries->history_around(trace_id(), kChat, 30);

    /* Two walks from the anchor: backwards for the older half, and with a negative offset for the newer one. The
       answer carries a message of another chat, which is not this query's to report. */
    REQUIRE(f.td->wait_for_function(td_api::getChatHistory::ID, kWait, 1));
    std::vector<td_api::object_ptr<td_api::message>> older;
    older.push_back(make_history_message(kChat, 30, kHusband, "anchor"));
    older.push_back(make_history_message(kChat, 20, kHusband, "older"));
    older.push_back(make_history_message(kChat + 1, 25, kFriend, "another chat"));
    f.td->respond<td_api::getChatHistory>(make_messages(std::move(older)));

    REQUIRE(f.td->wait_for_function(td_api::getChatHistory::ID, kWait, 2));
    std::vector<td_api::object_ptr<td_api::message>> newer;
    newer.push_back(make_history_message(kChat, 30, kHusband, "anchor"));
    newer.push_back(make_history_message(kChat, 40, kSelf, "newer", true));
    f.td->respond<td_api::getChatHistory>(make_messages(std::move(newer)));

    const auto answer = pending.result();
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == 3);
    CHECK(answer->at(0).message_id == 20);
    CHECK(answer->at(1).message_id == 30);
    CHECK(answer->at(1).text == "anchor");
    CHECK(answer->at(2).message_id == 40);
    CHECK(answer->at(2).is_outgoing);
    CHECK(answer->at(2).sender_user_id == kSelf);
    CHECK(answer->at(0).sent_at == std::chrono::sys_seconds{std::chrono::seconds{kServerTime}});

    /* Both requests named the triggering chat and the anchor; the one number that differs is the direction. */
    REQUIRE(f.td->with_request<td_api::getChatHistory>([](const td_api::getChatHistory& request) {
        return request.chat_id_ == kChat && request.from_message_id_ == 30 && request.offset_ == 0 &&
               std::cmp_equal(request.limit_, core::channel::kMaxMessages + 1);
    }));
    CHECK(f.td->count_where<td_api::getChatHistory>([](const td_api::getChatHistory& request) {
        return request.chat_id_ == kChat && request.from_message_id_ == 30 && request.offset_ < 0 &&
               std::cmp_equal(request.limit_, core::channel::kMaxMessages + 1);
    }) == 1);
}

TEST_CASE("queries: search_messages answers the triggering chat, at most 50, and passes the text",
          "[channel_tg][queries][RULE-ACCESS-09]") {
    Fixture f;
    auto pending = f.queries->search_messages(trace_id(), kChat, "dinner");

    std::vector<td_api::object_ptr<td_api::message>> messages;
    messages.reserve(61);
    /* The first one belongs to another chat: dropped, not handed on — the scope is enforced on the answer too. */
    messages.push_back(make_history_message(kChat + 1, 2000, kFriend, "dinner"));
    for (std::int64_t i = 0; i < 60; ++i)
        messages.push_back(make_history_message(kChat, 1000 + i, kHusband, "dinner"));
    REQUIRE(f.td->wait_for_function(td_api::searchChatMessages::ID, kWait));
    f.td->respond<td_api::searchChatMessages>(make_found(std::move(messages)));

    const auto answer = pending.result();
    REQUIRE(answer.has_value());
    REQUIRE(answer->size() == core::channel::kMaxMessages);
    CHECK(std::ranges::all_of(*answer, [](const core::channel::HistoryMessage& message) {
        return message.text == "dinner" && message.sender_user_id == kHusband;
    }));
    REQUIRE(f.td->with_request<td_api::searchChatMessages>([](const td_api::searchChatMessages& request) {
        return request.chat_id_ == kChat && request.query_ == "dinner" &&
               std::cmp_equal(request.limit_, core::channel::kMaxMessages);
    }));
}

TEST_CASE("queries: an empty answer is an empty result, not an error", "[channel_tg][queries][RULE-ACCESS-09]") {
    Fixture f;
    auto chats = f.queries->list_chats(trace_id());
    REQUIRE(f.td->wait_for_function(td_api::getChats::ID, kWait));
    f.td->respond<td_api::getChats>(make_chats({}));
    const auto chat_answer = chats.result();
    REQUIRE(chat_answer.has_value());
    CHECK(chat_answer->empty());

    auto found = f.queries->search_messages(trace_id(), kChat, "nothing");
    REQUIRE(f.td->wait_for_function(td_api::searchChatMessages::ID, kWait));
    f.td->respond<td_api::searchChatMessages>(make_found(std::vector<td_api::object_ptr<td_api::message>>{}));
    const auto found_answer = found.result();
    REQUIRE(found_answer.has_value());
    CHECK(found_answer->empty());
}

TEST_CASE("queries: a refusal is one channel_query_fail, logged once, and publishes nothing",
          "[channel_tg][queries][RULE-ACCESS-09][log]") {
    LogCapture logs;
    Fixture f;
    auto pending = f.queries->list_chats(trace_id());
    REQUIRE(f.td->wait_for_function(td_api::getChats::ID, kWait));
    f.td->respond<td_api::getChats>(td_api::make_object<td_api::error>(400, "Bad Request: chat not found"));

    const auto answer = pending.result();
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().code == ErrorCode::channel_query_fail);
    CHECK(answer.error().trace_id == trace_id());
    CHECK(answer.error().message.contains("400"));
    /* One line, at Error, naming the trace and the query — never the query's text and never TDLib's message. */
    const auto line = logs.line_containing(spdlog::level::level_enum::err, "channel_tg: query failed");
    REQUIRE(line.contains("query=getChats"));
    REQUIRE(line.contains("channel_query_fail"));
    CHECK(std::ranges::count_if(logs.lines(),
                                [](const std::string& entry) { return entry.contains("query failed"); }) == 1);
    /* A read never answers the husband: nothing was published, and no message was sent. */
    CHECK(f.published().empty());
    CHECK(f.count_sent(td_api::sendMessage::ID) == 0);
}

TEST_CASE("queries: a request TDLib never answers is answered at the deadline",
          "[channel_tg][queries][RULE-ACCESS-09][log]") {
    LogCapture logs;
    Fixture f;
    auto pending = f.queries->search_messages(trace_id(), kChat, "dinner");
    REQUIRE(f.td->wait_for_function(td_api::searchChatMessages::ID, kWait));
    /* The clock is the fixture's: the deadline passes exactly as a test says it does, and the receive loop's next
       iteration expires the slot — no coroutine waits on a TDLib that stopped answering. */
    f.clock->advance(ctg::kAnswerTimeout + std::chrono::milliseconds{1});
    REQUIRE(logs.wait_for_line(spdlog::level::level_enum::err, "was not answered before its deadline"));

    const auto answer = pending.result();
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().code == ErrorCode::channel_query_fail);
    CHECK(answer.error().trace_id == trace_id());
}

TEST_CASE("queries: stopping the channel answers a waiting query instead of leaving it suspended",
          "[channel_tg][queries][RULE-ACCESS-09]") {
    Fixture f;
    auto pending = f.queries->search_messages(trace_id(), kChat, "dinner");
    REQUIRE(f.td->wait_for_function(td_api::searchChatMessages::ID, kWait));
    f.channel->stop().wait();

    /* The loop that could have answered it is joined: the coroutine is answered here, not abandoned. */
    const auto answer = pending.result();
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().code == ErrorCode::channel_query_fail);
    CHECK(answer.error().message.contains("the channel stopped"));
}

TEST_CASE("queries: available_reactions answers what the chat offers, and nothing for a chat it cannot describe",
          "[channel_tg][queries]") {
    Fixture f;

    SECTION("the chat lists its reactions") {
        auto pending = f.queries->available_reactions(trace_id(), kChat);
        REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait));
        /* A custom reaction is not an emoji, so it is not one this build could send: it is left out of the answer
           rather than handed to a caller that would have to know the difference. */
        std::vector<td_api::object_ptr<td_api::ReactionType>> offered;
        offered.emplace_back(td_api::make_object<td_api::reactionTypeEmoji>("👍"));
        offered.emplace_back(td_api::make_object<td_api::reactionTypeEmoji>("🔥"));
        offered.emplace_back(td_api::make_object<td_api::reactionTypeCustomEmoji>(12345));
        auto chat = make_chat(kChat, "Husband");
        chat->available_reactions_ = td_api::make_object<td_api::chatAvailableReactionsSome>(std::move(offered), 3);
        f.td->respond<td_api::getChat>(std::move(chat));

        const auto answer = pending.result();
        REQUIRE(answer.has_value());
        CHECK_FALSE(answer->all);
        CHECK(answer->emoji == std::vector<std::string>{"👍", "🔥"});
        /* One getChat of the one chat the caller named. */
        REQUIRE(f.td->with_request<td_api::getChat>(
            [](const td_api::getChat& request) { return request.chat_id_ == kChat; }));
    }

    SECTION("the chat takes Telegram's own set") {
        auto pending = f.queries->available_reactions(trace_id(), kChat);
        REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait));
        auto chat = make_chat(kChat, "Husband");
        chat->available_reactions_ = td_api::make_object<td_api::chatAvailableReactionsAll>(1);
        f.td->respond<td_api::getChat>(std::move(chat));

        const auto answer = pending.result();
        REQUIRE(answer.has_value());
        CHECK(answer->all);
        CHECK(answer->emoji.empty());
    }

    SECTION("a chat TDLib does not describe offers no reaction") {
        auto pending = f.queries->available_reactions(trace_id(), kChat);
        REQUIRE(f.td->wait_for_function(td_api::getChat::ID, kWait));
        f.td->respond<td_api::getChat>(make_chat(kChat, "Husband"));

        const auto answer = pending.result();
        REQUIRE(answer.has_value());
        CHECK_FALSE(answer->all);
        CHECK(answer->emoji.empty());
    }
}

/* The media read (task 092's seam, RULE-CHAT-13): two requests — the file's metadata, then the download — and the bytes
   read off the path TDLib reports through updateFile. The cap is the one the filter applied, so a file the filter let in
   is not refused here by a second number. */
TEST_CASE("queries: download_media answers the file's bytes, after bounding it by the media cap",
          "[channel_tg][queries][RULE-CHAT-13]") {
    Fixture f;
    const auto path = write_temp("smlq_channel_tg_download_test", "voice-bytes");

    auto pending = f.queries->download_media(trace_id(), 42);
    /* The metadata first: its size is what decides whether this is a download at all. */
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    REQUIRE(f.td->with_request<td_api::getFile>([](const td_api::getFile& request) { return request.file_id_ == 42; }));
    f.td->respond<td_api::getFile>(make_file(42, 11));

    /* Then the download itself, from the start and to the end of the file: TDLib reports the completion by update. */
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    REQUIRE(f.td->with_request<td_api::downloadFile>([](const td_api::downloadFile& request) {
        return request.file_id_ == 42 && request.offset_ == 0 && request.limit_ == 0 && !request.synchronous_;
    }));
    f.td->respond<td_api::downloadFile>(make_file(42, 11));
    f.td->push_update(td_api::make_object<td_api::updateFile>(make_file(42, 11, path.string(), true)));

    const auto answer = pending.result();
    std::filesystem::remove(path);
    REQUIRE(answer.has_value());
    CHECK(*answer == "voice-bytes");
}

TEST_CASE("queries: a file over the media cap is refused before it is downloaded",
          "[channel_tg][queries][RULE-CHAT-13]") {
    constexpr std::uint64_t kCap = std::uint64_t{20} * 1024U * 1024U;
    Fixture f;

    auto pending = f.queries->download_media(trace_id(), 43);
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(43, static_cast<std::int64_t>(kCap) + 1));

    const auto answer = pending.result();
    REQUIRE_FALSE(answer.has_value());
    /* The cap has its own code, so a caller can tell "too big to read" from "the read failed". */
    CHECK(answer.error().code == ErrorCode::media_too_large);
    CHECK(answer.error().trace_id == trace_id());
    CHECK(answer.error().message.contains("over the 20971520-byte media cap"));
    /* The one thing the cap is for: no byte of it was asked for. */
    CHECK(f.count_sent(td_api::downloadFile::ID) == 0);
}

TEST_CASE("queries: a file TDLib already holds is read without asking for it again",
          "[channel_tg][queries][RULE-CHAT-13]") {
    Fixture f;
    const auto path = write_temp("smlq_channel_tg_cached_test", "cached");

    auto pending = f.queries->download_media(trace_id(), 44);
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(44, 6));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    /* Its answer already says the local copy is complete: nothing is waited for. */
    f.td->respond<td_api::downloadFile>(make_file(44, 6, path.string(), true));

    const auto answer = pending.result();
    std::filesystem::remove(path);
    REQUIRE(answer.has_value());
    CHECK(*answer == "cached");
}

TEST_CASE("queries: a download that stops without the file fails instead of waiting for its deadline",
          "[channel_tg][queries][RULE-CHAT-13]") {
    Fixture f;
    auto pending = f.queries->download_media(trace_id(), 45);
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(45, 8));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    f.td->respond<td_api::downloadFile>(make_file(45, 8));
    /* Running, then stopped without the file: the slot saw it run, so this is its failure. */
    f.td->push_update(td_api::make_object<td_api::updateFile>(make_file(45, 8)));
    auto stopped = make_file(45, 8);
    stopped->local_->is_downloading_active_ = false;
    f.td->push_update(td_api::make_object<td_api::updateFile>(std::move(stopped)));

    const auto answer = pending.result();
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().code == ErrorCode::media_download_fail);
    CHECK(answer.error().message.contains("ended without it"));
}

TEST_CASE("queries: a download TDLib never completes is answered at its own deadline",
          "[channel_tg][queries][RULE-CHAT-13]") {
    Fixture f;
    auto pending = f.queries->download_media(trace_id(), 46);
    REQUIRE(f.td->wait_for_function(td_api::getFile::ID, kWait));
    f.td->respond<td_api::getFile>(make_file(46, 9));
    REQUIRE(f.td->wait_for_function(td_api::downloadFile::ID, kWait));
    f.td->respond<td_api::downloadFile>(make_file(46, 9));

    /* The download's own bound, on the injected clock: the 5 s request deadline is for a TDLib answer, not for a file. */
    f.clock->advance(ctg::kDownloadTimeout + std::chrono::milliseconds{1});
    f.settle();

    const auto answer = pending.result();
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().code == ErrorCode::media_download_fail);
    CHECK(answer.error().trace_id == trace_id());
}
