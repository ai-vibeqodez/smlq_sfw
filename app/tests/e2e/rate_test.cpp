/** @file rate_test.cpp the four token buckets and the refusals of a send: E2E-RATE-01..11 over the real channel and
    fake TDLib client, and E2E-LIVE-05, the live reply whose pieces are paced by the chat quota through the production
    pipeline */

#include "channel_rig.hpp"
#include "graph_rig.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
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

/* The text of a sent message, the way TDLib carries it. */
std::string text_of(const td_api::sendMessage& send) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; a piece is text only
    const auto& content = static_cast<const td_api::inputMessageText&>(*send.input_message_content_);
    return content.text_->text_;
}

/* Five sentences over the forty characters: five pieces of a live reply, one `sendMessage` each. */
constexpr std::array<std::string_view, 5> kFivePieces{"The first sentence is long enough to leave while she writes.",
                                                      "The second sentence is long enough to leave the same way.",
                                                      "The third sentence is long enough to leave while she writes.",
                                                      "The fourth sentence is long enough to leave the same way.",
                                                      "The fifth sentence is the last one, however long it is."};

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

/* A send TDLib refuses outright never gets an outcome update, so the refusal itself is what the sent counter counts:
   an error, a 429 included beside its flood wait. The turn is over by then — its reply was logged as delivered before
   the send left — so this count is the metric set's only record that the reply never left the process. */
TEST_CASE("E2E-RATE-11 — a sendMessage TDLib refuses is counted", "[e2e][E2E-RATE-11]") {
    e2e::ChannelOptions options;
    options.config.outbound_rate = {100.0, 1.0 / 3.0};
    options.config.message_rate = {100.0, 1.0 / 3.0};
    e2e::E2eChannel channel{options};
    channel.send_command(7, "a");
    channel.respond_send_query_error(403, "CHAT_WRITE_FORBIDDEN");
    channel.send_command(7, "a");
    channel.respond_send(9000, 9001, e2e::kServerTime, "a", 7);
    channel.send_command(7, "a");
    channel.respond_send_query_error(429, "Too Many Requests: retry after 5");

    CHECK(channel.td()->count_where<td_api::sendMessage>(
              [](const td_api::sendMessage& send) { return send.chat_id_ == 7; }) == 3);
    /* The 403 is a send failure and the 429 the rate limit it is: one Error line for each, in that order. */
    const auto lines = channel.log().lines();
    std::vector<std::string> refused;
    for (const auto& line : lines)
        if (line.starts_with("[error] ") && line.contains("sendMessage rejected")) refused.push_back(line);
    REQUIRE(refused.size() == 2);
    CHECK(refused.at(0).contains("sendMessage rejected trace_id=0123456789abcdef chat_id=7 "
                                 "error_code=104 (channel_send_fail) tdlib code 403 CHAT_WRITE_FORBIDDEN"));
    CHECK(refused.at(1).contains("sendMessage rejected trace_id=0123456789abcdef chat_id=7 "
                                 "error_code=103 (channel_rate_limit) tdlib code 429"));
    CHECK(warns_with(channel, "flood-wait on sendMessage") == 1);
    CHECK(channel.metric("tg_messages_sent_total", R"({status="error"})") == 2);
    CHECK(channel.metric("tg_messages_sent_total", R"({status="ok"})") == 1);
    CHECK(channel.metric("flood_wait_total") == 1);
}

/* E2E-LIVE-05 (docs/e2e/live-reply.md) runs here because it is the chat quota's case as much as the live reply's: the
   production pipeline and the production channel on one clock, which the sleeper advances. Each piece of a live reply
   is one `sendMessage` and the chat's bucket holds two, so unpaced pieces, 1,500 ms apart, go out as 1, 2, 3, 5 — the
   fourth is refused at the chat quota. The pause behind every later piece is the policy's draw moved up to one refill
   period of `telegram.message_rate` plus the 250 ms margin, so each piece finds the token the last one spent. */
TEST_CASE("E2E-LIVE-05 — a five-piece reply is delivered whole at the default quota", "[e2e][E2E-LIVE-05]") {
    /* The per-chat defaults stand: `telegram.message_rate.burst=2`, `telegram.message_rate.refill_per_sec=1/3`. */
    e2e::ChannelOptions options;
    e2e::GraphPacing pacing{.echo_delay = std::chrono::milliseconds{1500}, .clocked_sleep = true};
    e2e::E2eGraph graph{options, pacing};
    std::string reply;
    for (const auto piece : kFivePieces)
        reply += std::string{piece} + " ";
    graph.model()->reply = std::move(reply);
    auto& channel = graph.channel();

    channel.inject(e2e::E2eChannel::message(e2e::kChat, e2e::kHusband, "hello", 501));
    /* The reply is whole once its line is logged: it is written after the last piece reached the channel. */
    REQUIRE(channel.log().wait_for_line(spdlog::level::info, "brain: reply delivered"));

    CHECK(channel.td()->count_where<td_api::sendMessage>(
              [](const td_api::sendMessage& send) { return send.chat_id_ == e2e::kChat; }) == 5);
    /* The five pieces in order, none missing from the middle. */
    CHECK(channel.td()->collect<td_api::sendMessage>(text_of) ==
          std::vector<std::string>{kFivePieces.begin(), kFivePieces.end()});
    INFO("the channel refused a piece: " << channel.log().line_containing("sendMessage dropped"));
    CHECK(channel.log().line_containing("sendMessage dropped").empty());
    CHECK(graph.asked_pauses() ==
          std::vector<std::chrono::milliseconds>{std::chrono::milliseconds{1500}, std::chrono::milliseconds{3250},
                                                 std::chrono::milliseconds{3250}, std::chrono::milliseconds{3250},
                                                 std::chrono::milliseconds{3250}});
    CHECK(channel.metric("tg_messages_sent_total", R"({status="dropped"})") == 0);
    /* One line, and the five pieces it names. (`REQUIRE_FALSE` is avoided on purpose: its `Normal | FalseTest` flag
       combination is what the static analyzer reads as a cast out of range inside Catch2's own header.) */
    std::vector<std::string> delivered;
    for (const auto& line : channel.log().lines())
        if (line.contains("brain: reply delivered")) delivered.push_back(line);
    REQUIRE(delivered.size() == 1);
    CHECK(delivered.front().contains("pieces=5 status=ok"));
}
