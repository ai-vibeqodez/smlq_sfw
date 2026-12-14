/** @file inbound_groups_test.cpp the group-answering graph case: E2E-CHAT-17 — a group's message is answered only
    behind `telegram.answer_groups`, over the real channel and the fake TDLib client */

#include "channel_rig.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sqlite3.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace td_api = td::td_api;

namespace {

std::int64_t count_rows(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard{db, &sqlite3_close};
    sqlite3_stmt* statement = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query{statement, &sqlite3_finalize};
    REQUIRE(sqlite3_step(statement) == SQLITE_ROW);
    return sqlite3_column_int64(statement, 0);
}

std::int64_t rows_for(e2e::E2eChannel& channel, std::int64_t chat, std::int64_t message) {
    return count_rows(channel.db_path(), "SELECT COUNT(*) FROM conversation_messages WHERE chat_id=" +
                                             std::to_string(chat) + " AND message_id=" + std::to_string(message));
}

std::int64_t logs_with(e2e::E2eChannel& channel, spdlog::level::level_enum level, std::string_view text) {
    std::int64_t count = 0;
    for (const auto& line : channel.log().lines())
        if (line.starts_with(fmt::format("[{}] ", spdlog::level::to_string_view(level))) && line.contains(text))
            ++count;
    return count;
}

std::int64_t drop_lines(e2e::E2eChannel& channel) {
    std::int64_t count = 0;
    for (const auto& line : channel.log().lines())
        if (line.contains("filter drop") || line.contains("dropped —")) ++count;
    return count;
}

} // namespace

TEST_CASE("E2E-CHAT-17 — A group is answered only behind telegram.answer_groups", "[e2e][E2E-CHAT-17]") {
    constexpr std::int64_t kGroupChat = 900;

    /* (1) The default: a group is not answered, and the drop names the switch that would. */
    {
        e2e::E2eChannel channel;
        channel.know_chat(kGroupChat, td_api::make_object<td_api::chatTypeSupergroup>());
        const double filtered = channel.metric("tg_messages_received_total", R"({status="filtered"})");
        const double accepted = channel.metric("tg_messages_received_total", R"({status="accepted"})");
        channel.inject(e2e::E2eChannel::message(kGroupChat, e2e::kHusband, "привет", 1901));

        CHECK(logs_with(channel, spdlog::level::debug, "group answering is off") == 1);
        CHECK(channel.metric("tg_messages_received_total", R"({status="filtered"})") == filtered + 1);
        CHECK(channel.metric("tg_messages_received_total", R"({status="accepted"})") == accepted);
        CHECK(drop_lines(channel) == 1);
        CHECK(channel.published().empty());
        CHECK(rows_for(channel, kGroupChat, 1901) == 0);
    }
    /* (2) The operator opened it: the group's message is answered as a private chat's is. */
    {
        e2e::ChannelOptions options;
        options.config.answer_groups = true;
        e2e::E2eChannel channel{options};
        channel.know_chat(kGroupChat, td_api::make_object<td_api::chatTypeBasicGroup>());
        const double filtered = channel.metric("tg_messages_received_total", R"({status="filtered"})");
        const double accepted = channel.metric("tg_messages_received_total", R"({status="accepted"})");
        channel.inject(e2e::E2eChannel::message(kGroupChat, e2e::kHusband, "привет", 1902));

        CHECK(channel.metric("tg_messages_received_total", R"({status="accepted"})") == accepted + 1);
        CHECK(channel.metric("tg_messages_received_total", R"({status="filtered"})") == filtered);
        CHECK(drop_lines(channel) == 0);
        REQUIRE(channel.published().size() == 1);
        CHECK(channel.published().at(0).message.chat_id == kGroupChat);
        CHECK(rows_for(channel, kGroupChat, 1902) == 1);
    }
}
