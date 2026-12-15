/** @file memory_test.cpp the first graph turn case: E2E-MEMORY-01, both directions stored with Telegram's ids and dates */

#include "graph_rig.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sqlite3.h>

#include <fmt/core.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace {

struct StoredMessage {
    std::string direction;
    std::string text;
    std::string created_at;
    std::string source;
};

std::optional<StoredMessage> stored(const std::string& path, std::int64_t chat, std::int64_t message) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard{db, &sqlite3_close};
    const std::string sql =
        "SELECT direction, text, created_at, source FROM conversation_messages WHERE chat_id=? AND message_id=?";
    sqlite3_stmt* statement = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query{statement, &sqlite3_finalize};
    sqlite3_bind_int64(statement, 1, chat);
    sqlite3_bind_int64(statement, 2, message);
    if (sqlite3_step(statement) != SQLITE_ROW) return std::nullopt;
    const auto column = [&](int index) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) — sqlite3's own text accessor
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(statement, index));
        return std::string{text == nullptr ? "" : text};
    };
    return StoredMessage{.direction = column(0), .text = column(1), .created_at = column(2), .source = column(3)};
}

/* A missing row is a failure with a readable message, not an unchecked optional. */
StoredMessage require_stored(std::optional<StoredMessage> row) {
    if (!row) throw std::runtime_error("e2e: the expected conversation row is missing");
    return *row;
}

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

} // namespace

TEST_CASE("E2E-MEMORY-01 — Both directions are stored under Telegram's own ids and dates", "[e2e][E2E-MEMORY-01]") {
    e2e::E2eGraph graph;
    auto& channel = graph.channel();
    const double saves = channel.metric("memory_save_total", "{status=\"ok\"}");

    channel.inject(e2e::E2eChannel::message(e2e::kChat, e2e::kHusband, "привет", 2001, 1'765'000'000));
    REQUIRE(channel.td()->wait_for_function(td_api::sendMessage::ID, std::chrono::seconds{2}));
    channel.respond_send(9000, 9001, 1'765'000'001, "готово", e2e::kChat);

    const auto in = require_stored(stored(channel.db_path(), e2e::kChat, 2001));
    CHECK(in.direction == "in");
    CHECK(in.text == "привет");
    CHECK(in.created_at == "2025-12-06T05:46:40Z");
    CHECK(in.source == "live");

    const auto out = require_stored(stored(channel.db_path(), e2e::kChat, 9001));
    CHECK(out.direction == "out");
    CHECK(out.text == "готово");
    CHECK(out.created_at == "2025-12-06T05:46:41Z");
    CHECK(out.source == "live");

    CHECK(channel.metric("memory_save_total", "{status=\"ok\"}") >= saves + 2);
    CHECK(channel.metric("tg_messages_sent_total", "{status=\"ok\"}") == 1);
}

TEST_CASE("E2E-MEMORY-02 — A send Telegram refused stores nothing", "[e2e][E2E-MEMORY-02]") {
    e2e::E2eGraph graph;
    auto& channel = graph.channel();
    channel.inject(e2e::E2eChannel::message(e2e::kChat, e2e::kHusband, "hi", 2002, 1'765'000'001));
    REQUIRE(channel.td()->wait_for_function(td_api::sendMessage::ID, std::chrono::seconds{2}));
    channel.respond_send_error(400, "MESSAGE_TEXT_EMPTY");
    const auto outbound =
        count_rows(channel.db_path(), "SELECT COUNT(*) FROM conversation_messages WHERE direction='out'");
    CHECK(outbound == 0);
    CHECK(channel.log().line_containing(spdlog::level::err, "message send failed").contains("channel_send_fail"));
    CHECK(channel.metric("tg_messages_sent_total", R"({status="error"})") == 1);
}

TEST_CASE("E2E-MEMORY-07 — The prompt window is the newest 24 messages, oldest first", "[e2e][E2E-MEMORY-07]") {
    e2e::ChannelOptions options;
    options.start_writer = false;
    e2e::E2eGraph graph{options};
    auto& channel = graph.channel();
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(channel.db_path().c_str(), &db) == SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard{db, &sqlite3_close};
    for (std::int64_t index = 0; index < 30; ++index) {
        const auto statement = fmt::format(
            "INSERT INTO conversation_messages (chat_id, message_id, sender_user_id, direction, text, created_at, "
            "source, kind) VALUES ({}, {}, {}, '{}', 'm{}', '2025-12-06T05:{:02d}:{:02d}Z', 'live', 'text')",
            e2e::kChat, 100 + index, e2e::kHusband, index % 2 == 0 ? "in" : "out", index, 46 + (index / 60),
            index % 60);
        REQUIRE(sqlite3_exec(db, statement.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    channel.inject(e2e::E2eChannel::message(e2e::kChat, e2e::kHusband, "свежее", 2007, e2e::kServerTime + 1000));
    REQUIRE(e2e::wait_until([&] { return !e2e::reply_requests(*graph.model()).empty(); }));
    for (const auto& line : graph.channel().log().lines())
        if (line.contains("brain: prompt")) UNSCOPED_INFO(line);
    CHECK(graph.channel().log().line_containing(spdlog::level::debug, "messages=26 selected=25").size() > 0);
    CHECK(e2e::reply_requests(*graph.model()).front().messages.size() == 26);
}
