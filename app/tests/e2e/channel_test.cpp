/** @file channel_test.cpp the channel-only graph cases: E2E-CHAT-01, our own messages are never inbound traffic, and
    E2E-CHAT-16, a forwarded text post is published with its mark */

#include "channel_rig.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sqlite3.h>

#include <cstdint>
#include <memory>
#include <string>

namespace td_api = td::td_api;

namespace {

/* One COUNT over the run's conversation file; the store's WAL allows a second reader. */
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

TEST_CASE("E2E-CHAT-01 — Our own words are never inbound traffic: outgoing, and self-sent from another session",
          "[e2e][E2E-CHAT-01]") {
    e2e::E2eChannel rig;
    const double accepted = rig.metric("tg_messages_received_total", "{status=\"accepted\"}");
    const double filtered = rig.metric("tg_messages_received_total", "{status=\"filtered\"}");

    rig.inject(e2e::E2eChannel::message(e2e::kChat, e2e::kSelf, "my own echo", 1301, e2e::kServerTime,
                                        /*outgoing=*/true));
    rig.inject(e2e::E2eChannel::message(e2e::kChat, e2e::kSelf, "my own other session", 1302, e2e::kServerTime,
                                        /*outgoing=*/false));

    CHECK(rig.metric("tg_messages_received_total", "{status=\"accepted\"}") == accepted);
    CHECK(rig.metric("tg_messages_received_total", "{status=\"filtered\"}") == filtered + 1);
    CHECK(rig.log().line_containing(spdlog::level::trace, "filter drop — is_outgoing chat=403 msg=1301").size() > 0);
    CHECK(rig.log().line_containing(spdlog::level::trace, "filter drop — self-sent chat=403 msg=1302").size() > 0);
    CHECK(rig.published().empty());
    CHECK(count_rows(rig.db_path(),
                     "SELECT COUNT(*) FROM conversation_messages WHERE chat_id=403 AND message_id IN (1301, 1302)") ==
          0);
}

/* A forwarded text post is accepted like any other and published with the mark the store keeps: TDLib's own fact is
   the only source of it, and it never reaches the text, the log or the reply. The store's row carries
   `kind='forwarded'`, so a prompt months later frames the words instead of reading them as his. */
TEST_CASE("E2E-CHAT-16 — A forwarded text post is published with its mark", "[e2e][E2E-CHAT-16]") {
    e2e::E2eChannel rig;
    const double accepted = rig.metric("tg_messages_received_total", "{status=\"accepted\"}");

    auto post = e2e::E2eChannel::message(e2e::kChat, e2e::kHusband, "переслано из канала", 1901, e2e::kServerTime);
    post->forward_info_ = td_api::make_object<td_api::messageForwardInfo>(
        td_api::make_object<td_api::messageOriginUser>(static_cast<std::int64_t>(e2e::kHusband)), e2e::kServerTime,
        nullptr, "");
    rig.inject(std::move(post));

    CHECK(rig.metric("tg_messages_received_total", "{status=\"accepted\"}") == accepted + 1);
    CHECK(!rig.log().line_containing(spdlog::level::info, "accepted msg chat=403 msg=1901").empty());
    CHECK(rig.log().line_containing(spdlog::level::trace, "filter drop").empty());
    CHECK(count_rows(rig.db_path(),
                     "SELECT COUNT(*) FROM conversation_messages WHERE chat_id=403 AND message_id=1901 AND "
                     "kind='forwarded'") == 1);
}
