/** @file rate_test.cpp the four token buckets: E2E-RATE-01..10 over the real channel and fake TDLib client */

#include "channel_rig.hpp"
#include "graph_rig.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace {

std::int64_t warns_with(e2e::E2eChannel& channel, std::string_view text) {
    std::int64_t count = 0;
    for (const auto& line : channel.log().lines())
        if (line.starts_with("[warning] ") && line.contains(text)) ++count;
    return count;
}

td_api::object_ptr<td_api::ChatType> private_chat() {
    return td_api::make_object<td_api::chatTypePrivate>();
}

void learn_chats(e2e::E2eChannel& channel, const std::vector<std::int64_t>& chats) {
    for (const auto chat : chats)
        channel.know_chat(chat, private_chat());
}

} // namespace

TEST_CASE("E2E-RATE-01 — a contact's fourth message is dropped, and the next token answers it", "[e2e][E2E-RATE-01]") {
    e2e::ChannelOptions options;
    options.husband = 10;
    options.contacts = {7, 8};
    options.config.contact_rate = {3.0, 1.0 / 3.0};
    options.config.message_rate = {10.0, 1.0 / 3.0};
    options.config.outbound_rate = {100.0, 1.0 / 3.0};
    e2e::E2eGraph graph{options};
    learn_chats(graph.channel(), {7, 8});

    graph.channel().inject(e2e::E2eChannel::message(7, 7, "a", 101));
    graph.channel().inject(e2e::E2eChannel::message(7, 7, "b", 102));
    graph.channel().inject(e2e::E2eChannel::message(7, 7, "c", 103));
    graph.channel().inject(e2e::E2eChannel::message(7, 7, "d", 104));
    graph.channel().inject(e2e::E2eChannel::message(8, 8, "other", 201));
    graph.channel().clock()->advance(std::chrono::seconds{3});
    graph.channel().inject(e2e::E2eChannel::message(7, 7, "d", 104));
    REQUIRE(e2e::wait_until([&] {
        return graph.channel().td()->count_where<td_api::sendMessage>(
                   [](const td_api::sendMessage& send) { return send.chat_id_ == 7; }) >= 2;
    }));

    CHECK(warns_with(graph.channel(), "sender_uid=7") == 1);
    CHECK(warns_with(graph.channel(), "sender_uid=8") == 0);
    CHECK(graph.channel().td()->count_where<td_api::sendMessage>(
              [](const td_api::sendMessage& send) { return send.chat_id_ == 7; }) == 2);
    CHECK(graph.channel().td()->count_where<td_api::viewMessages>(
              [](const td_api::viewMessages& view) { return view.chat_id_ == 7; }) == 4);
}

TEST_CASE("E2E-RATE-02 — the husband's tier is 20/2 and still bounded", "[e2e][E2E-RATE-02]") {
    e2e::ChannelOptions options;
    options.husband = 10;
    options.contacts = {7};
    options.config.message_rate = {200.0, 1.0 / 3.0};
    options.config.outbound_rate = {200.0, 1.0 / 3.0};
    e2e::E2eGraph graph{options};
    learn_chats(graph.channel(), {7, 10});

    for (std::int64_t id = 501; id <= 521; ++id)
        graph.channel().inject(e2e::E2eChannel::message(10, 10, "him", id));
    for (std::int64_t id = 601; id <= 603; ++id)
        graph.channel().inject(e2e::E2eChannel::message(7, 7, "them", id));

    CHECK(warns_with(graph.channel(), "sender_uid=10") == 1);
    CHECK(warns_with(graph.channel(), "sender_uid=7") == 0);
    /* The lane answers the two chats after the receive loop settled: the reply of the second one is a turn of its own. */
    const auto replies = [&graph] {
        return graph.channel().td()->count_where<td_api::sendMessage>(
            [](const td_api::sendMessage& send) { return send.chat_id_ == 10 || send.chat_id_ == 7; });
    };
    REQUIRE(e2e::wait_until([&] { return replies() >= 2; }));
    CHECK(replies() >= 2);
}

TEST_CASE("E2E-RATE-03 — the sender buckets follow the allowlist, and only the husband is pinned",
          "[e2e][E2E-RATE-03]") {
    e2e::ChannelOptions options;
    options.husband = 10;
    options.contacts = {7};
    options.config.message_rate = {200.0, 1.0 / 3.0};
    options.config.outbound_rate = {200.0, 1.0 / 3.0};
    e2e::E2eGraph graph{options};
    learn_chats(graph.channel(), {7, 10});

    for (std::int64_t id = 101; id <= 104; ++id)
        graph.channel().inject(e2e::E2eChannel::message(7, 7, "them", id));
    for (std::int64_t id = 501; id <= 523; ++id)
        graph.channel().inject(e2e::E2eChannel::message(10, 10, "him", id));
    graph.channel().clock()->advance(std::chrono::seconds{1});
    graph.channel().contact_change(7, false);
    graph.channel().contact_change(7, true);
    graph.channel().clock()->advance(std::chrono::seconds{1});
    for (std::int64_t id = 301; id <= 304; ++id)
        graph.channel().inject(e2e::E2eChannel::message(7, 7, "them", id));
    for (std::int64_t id = 524; id <= 530; ++id)
        graph.channel().inject(e2e::E2eChannel::message(10, 10, "him", id));

    CHECK(warns_with(graph.channel(), "sender_uid=7") == 2);
    CHECK(warns_with(graph.channel(), "sender_uid=10") == 6);
}

TEST_CASE("E2E-RATE-04 — a throttled message has no side effect at all", "[e2e][E2E-RATE-04]") {
    e2e::ChannelOptions options;
    options.husband = 10;
    options.contacts = {7};
    options.config.contact_rate = {1.0, 1.0 / 3.0};
    options.config.message_rate = {100.0, 1.0 / 3.0};
    options.config.outbound_rate = {100.0, 1.0 / 3.0};
    /* No writer: the stored window is empty, so this rate case counts the turn's own calls (reply, mood, standing)
       without the recall rewrite a stored copy of the same message would add. */
    options.start_writer = false;
    e2e::E2eGraph graph{options};
    learn_chats(graph.channel(), {7});

    graph.channel().inject(e2e::E2eChannel::message(7, 7, "first", 700));
    REQUIRE(e2e::wait_until([&] { return graph.channel().count_sent(td_api::sendMessage::ID) >= 1; }));
    graph.channel().inject(e2e::E2eChannel::message(7, 7, "second", 701));

    CHECK(warns_with(graph.channel(), "sender_uid=7") == 1);
    CHECK(graph.channel().count_sent(td_api::viewMessages::ID) == 1);
    CHECK(graph.channel().count_sent(td_api::sendChatAction::ID) == 1);
    CHECK(graph.channel().count_sent(td_api::sendMessage::ID) == 1);
    CHECK(graph.channel().published().size() == 1);
    /* The one turn's reply, its mood proposal and its standing proposal: a contact's turn, so all three, each after
       the one before it. */
    REQUIRE(e2e::wait_until([&] { return graph.model()->recorded().size() >= 3; }));
    CHECK(graph.model()->recorded().size() == 3);
}

TEST_CASE("E2E-RATE-05 — a third part in one chat is dropped at the chat quota", "[e2e][E2E-RATE-05]") {
    e2e::ChannelOptions options;
    options.config.message_rate = {2.0, 1.0 / 3.0};
    options.config.outbound_rate = {100.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    for (int i = 0; i < 3; ++i)
        channel.send_command(7, "a");
    channel.respond_send(9000, 9001, e2e::kServerTime, "a", 7);
    channel.respond_send(9002, 9003, e2e::kServerTime, "a", 7);

    CHECK(channel.td()->count_where<td_api::sendMessage>(
              [](const td_api::sendMessage& send) { return send.chat_id_ == 7; }) == 2);
    CHECK(warns_with(channel, "chat quota") == 1);
    CHECK(channel.metric("tg_messages_sent_total", R"({status="dropped"})") == 1);
    CHECK(channel.metric("tg_messages_sent_total", R"({status="ok"})") == 2);
}

TEST_CASE("E2E-RATE-06 — the process-wide ceiling drops the throttled request past its burst", "[e2e][E2E-RATE-06]") {
    e2e::ChannelOptions options;
    options.config.outbound_rate = {2.0, 1.0 / 3.0};
    options.config.message_rate = {100.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    channel.send_command(7, "a");
    channel.send_typing(7);
    channel.send_command(8, "a");
    channel.respond_send(9000, 9001, e2e::kServerTime, "a", 7);
    channel.clock()->advance(std::chrono::seconds{3});
    channel.send_typing(8);

    CHECK(channel.count_sent(td_api::sendMessage::ID) == 1);
    CHECK(channel.count_sent(td_api::sendChatAction::ID) == 2);
    CHECK(channel.td()->count_where<td_api::sendMessage>(
              [](const td_api::sendMessage& send) { return send.chat_id_ == 8; }) == 0);
    CHECK(warns_with(channel, "global ceiling") == 1);
    CHECK(channel.metric("tg_messages_sent_total", R"({status="dropped"})") == 1);
}

TEST_CASE("E2E-RATE-07 — the flood pause refuses first, costs no token, and is only ever extended",
          "[e2e][E2E-RATE-07]") {
    e2e::ChannelOptions options;
    options.config.outbound_rate = {3.0, 0.01};
    options.config.message_rate = {100.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    channel.publish_send(7, "a");
    channel.publish_send(8, "a");
    channel.settle();
    channel.respond_send_query_error(429, "Too Many Requests: retry after 30");
    channel.respond_send_query_error(429, "Too Many Requests: retry after 5");
    channel.clock()->advance(std::chrono::seconds{10});
    channel.send_command(9, "a");
    channel.send_typing(9);
    channel.clock()->advance(std::chrono::seconds{20});
    channel.send_command(11, "a");
    channel.send_command(12, "a");
    channel.respond_send(9000, 9001, e2e::kServerTime, "a", 11);

    CHECK(warns_with(channel, "flood-wait cooldown") == 2);
    CHECK(warns_with(channel, "global ceiling") == 1);
    CHECK(channel.metric("tg_messages_sent_total", R"({status="ok"})") == 1);
    CHECK(channel.count_sent(td_api::sendMessage::ID) == 3);
}

TEST_CASE("E2E-RATE-08 — a chat over its own quota spares the shared bucket", "[e2e][E2E-RATE-08]") {
    e2e::ChannelOptions options;
    options.config.outbound_rate = {2.0, 1.0 / 3.0};
    options.config.message_rate = {1.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    channel.send_command(7, "a");
    channel.send_command(7, "b");
    channel.send_typing(7);

    CHECK(warns_with(channel, "chat quota") == 1);
    CHECK(warns_with(channel, "global ceiling") == 0);
    CHECK(channel.count_sent(td_api::sendChatAction::ID) == 1);
}

TEST_CASE("E2E-RATE-09 — a 429 with no number means 30 s, and one past an hour is capped", "[e2e][E2E-RATE-09]") {
    e2e::ChannelOptions options;
    options.config.outbound_rate = {100.0, 1.0 / 3.0};
    options.config.message_rate = {100.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    channel.send_command(7, "a");
    channel.respond_send_query_error(429, "Too Many Requests");
    channel.clock()->advance(std::chrono::seconds{29});
    channel.send_typing(7);
    channel.clock()->advance(std::chrono::seconds{1});
    channel.send_typing(7);
    channel.clock()->advance(std::chrono::seconds{1});
    channel.send_command(8, "a");
    channel.respond_send_query_error(429, "Too Many Requests: retry after 7200");
    channel.clock()->advance(std::chrono::seconds{3630});
    channel.send_typing(8);
    channel.clock()->advance(std::chrono::seconds{1});
    channel.send_typing(8);

    CHECK(channel.count_sent(td_api::sendChatAction::ID) == 3);
    CHECK(warns_with(channel, "flood-wait on sendMessage") == 2);
    CHECK(warns_with(channel, "flood-wait cooldown") == 1);
    CHECK(warns_with(channel, "Telegram asked for more; capped at 1h") == 1);
}

TEST_CASE("E2E-RATE-10 — the bucket maps hold 1,024 rows, and a forgotten chat starts over full",
          "[e2e][E2E-RATE-10]") {
    e2e::ChannelOptions options;
    options.config.message_rate = {1.0, 1.0 / 3.0};
    options.config.outbound_rate = {4096.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    for (std::int64_t chat = 1; chat <= 1025; ++chat)
        channel.publish_send(chat, "a");
    channel.settle();
    channel.send_command(1, "a");
    channel.clock()->advance(std::chrono::seconds{1});
    channel.send_command(1, "a");

    CHECK(channel.td()->count_where<td_api::sendMessage>(
              [](const td_api::sendMessage& send) { return send.chat_id_ == 1; }) == 2);
    CHECK(warns_with(channel, "chat_id=1") == 1);
    CHECK(warns_with(channel, "global ceiling") == 0);
}
