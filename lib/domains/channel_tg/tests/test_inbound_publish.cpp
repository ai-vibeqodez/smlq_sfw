/** @file test_inbound_publish.cpp What an accepted message becomes: the event, its trace id, the read receipt, the
    counters */

#include "channel_tg/tg_channel.hpp"

#include "channel_fixture.hpp"

#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/trace_id.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <catch2/catch_test_macros.hpp>
#include <td/telegram/td_api.h>
#include <td/telegram/td_api.hpp>
#include <fmt/core.h>

#include <chrono>
#include <memory>
#include <string>

namespace td_api = td::td_api;
namespace core = aw::smlq_sfw::core;
using aw::smlq_sfw::core::ReceiveStatus;
using aw::smlq_sfw::core::TelegramConfig;

namespace {

/* The fixture's names, as declarations: the lint forbids a using-directive and the header's namespace keeps them
   out of every other includer. */
using channel_tg_test::Fixture;
using channel_tg_test::kChat;
using channel_tg_test::kFriend;
using channel_tg_test::kHusband;
using channel_tg_test::kServerTime;

/* TDLib's own fact that a post was forwarded: where it came from and when, with no source message — the channel reads
   neither, only that the fact is there. */
td_api::object_ptr<td_api::messageForwardInfo> forward_info() {
    return td_api::make_object<td_api::messageForwardInfo>(
        td_api::make_object<td_api::messageOriginUser>(static_cast<std::int64_t>(kFriend)), 1600000000, nullptr, "");
}

TEST_CASE("channel_tg: factory builds a channel and its read side over one session", "[channel_tg]") {
    auto bus = std::make_shared<aw::tobus::InProcessBus>();
    const auto parts = aw::smlq_sfw::channel_tg::create_channel(
        bus, TelegramConfig{}, std::make_shared<aw::smlq_sfw::core::ITelemetry>(), core::MediaConfig{});
    REQUIRE(parts.channel != nullptr);
    REQUIRE(parts.queries != nullptr);
}

TEST_CASE("channel_tg: updateNewMessage publishes MessageReceivedEvent", "[channel_tg][dispatch]") {
    Fixture f;
    f.load_contacts({kFriend});
    /* Dated a day after the server's now, in Unix seconds like TDLib's int32 date_, so the backlog filter passes it;
       the event must carry that date, not the epoch default a subscriber could not tell from a real one. */
    const auto sent = static_cast<std::int64_t>(kServerTime) + (std::int64_t{24} * 3600);
    auto first = f.make_msg(kChat, kFriend, "hello");
    first->date_ = static_cast<std::int32_t>(sent);
    f.feed(std::move(first));
    f.feed(f.make_msg(kChat, kFriend, "again"));

    REQUIRE(f.published().size() == 2);
    REQUIRE(f.published().at(0).message.text == "hello");
    REQUIRE(f.published().at(0).message.chat_id == kChat);
    REQUIRE(f.published().at(0).message.sender_user_id == kFriend);
    REQUIRE(f.published().at(0).message.received_at == std::chrono::sys_seconds{std::chrono::seconds{sent}});
    /* Inbound trace ids come from the injected source and follow the core::TraceId contract. */
    for (const auto& evt : f.published()) {
        REQUIRE(core::is_trace_id(evt.trace_id));
    }
}

/* A forwarded text post is accepted as before, and published with the mark that tells its words from his: the fact
   comes from TDLib, never from the text or the sender. */
TEST_CASE("channel_tg: a forwarded text post is published with its mark", "[channel_tg][dispatch]") {
    Fixture f;
    f.load_contacts({kFriend});
    auto forwarded = f.make_msg(kChat, kFriend, "from another channel");
    forwarded->forward_info_ = forward_info();
    f.feed(std::move(forwarded));
    f.feed(f.make_msg(kChat, kFriend, "his own words"));

    REQUIRE(f.published().size() == 2);
    REQUIRE(f.published().at(0).message.forwarded);
    REQUIRE(f.published().at(0).message.text == "from another channel");
    REQUIRE_FALSE(f.published().at(1).message.forwarded);
}

TEST_CASE("channel_tg: rejected / empty messages are not published", "[channel_tg][dispatch][RULE-CHAT-07]") {
    Fixture f;
    f.authorize();
    /* The last message is accepted, so the loop provably processed the three before it and carried on. */
    f.feed(f.make_msg(kChat, kHusband, "", false));
    f.know_chat(-5, td_api::make_object<td_api::chatTypeBasicGroup>());
    f.feed(f.make_msg(-5, kHusband, "group"));
    f.feed(f.make_msg(kChat, kHusband, "mine", true));
    f.feed(f.make_msg(kChat, kHusband, "good"));
    REQUIRE(f.published().size() == 1);
    REQUIRE(f.published().at(0).message.text == "good");
}

TEST_CASE("channel_tg: null update payloads are ignored", "[channel_tg][dispatch]") {
    Fixture f;
    f.td->push_update(td_api::make_object<td_api::updateNewMessage>(nullptr));
    f.td->push_update(nullptr);
    f.settle();
    REQUIRE(f.published().empty());
    REQUIRE(f.telemetry->received().empty());
}

TEST_CASE("channel_tg: unrelated updates are tolerated", "[channel_tg][dispatch]") {
    Fixture f;
    f.td->push_update(td_api::make_object<td_api::updateOption>("x", nullptr));
    f.td->push_update(td_api::make_object<td_api::updateAnimationSearchParameters>("p", std::vector<std::string>{}));
    f.td->push_update(
        td_api::make_object<td_api::updateConnectionState>(td_api::make_object<td_api::connectionStateReady>()));
    f.settle();
    REQUIRE(f.published().empty());
    REQUIRE(f.td->sent_function_ids().empty());
}

/* Every accepted message carries a trace id from the injected source, so the id a reply is correlated by is the
   test's to pin. */
TEST_CASE("channel_tg: MessageReceivedEvent carries the trace id from the injected source", "[channel_tg][dispatch]") {
    Fixture f;
    f.authorize();

    f.feed(f.make_msg(kChat, kHusband, "trace me"));
    REQUIRE(f.published().size() == 1);
    /* testing::make_test_channel numbers ids from 1; authorisation itself publishes nothing. */
    REQUIRE(f.published().at(0).trace_id == "0000000000000001");
}
TEST_CASE("channel_tg: an accepted message is marked read with viewMessages", "[channel_tg][dispatch][RULE-RATE-04]") {
    Fixture f;
    f.load_contacts({kFriend});
    f.td->clear_sent(); /* the receipt is the only request this path makes */
    f.feed(f.make_msg(kChat, kFriend, "hello"));

    REQUIRE(f.published().size() == 1);
    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::viewMessages::ID});
    REQUIRE(f.td->with_request<td_api::viewMessages>([&](const td_api::viewMessages& v) {
        return v.chat_id_ == kChat &&
               v.message_ids_ == std::vector<std::int64_t>{f.published().at(0).message.message_id} && v.force_read_;
    }));
}
TEST_CASE("channel_tg: inbound messages are counted accepted or filtered", "[channel_tg][telemetry]") {
    Fixture f;
    f.load_contacts({kFriend});
    f.feed(f.make_msg(kChat, kFriend, "hello"));      /* accepted */
    f.feed(f.make_msg(kChat, 999, "stranger"));       /* allowlist */
    f.feed(f.make_msg(kChat, kFriend, ""));           /* empty text */
    f.feed(f.make_msg(kChat, kFriend, "mine", true)); /* own echo: not inbound traffic */
    REQUIRE(f.telemetry->received() ==
            std::vector<ReceiveStatus>{ReceiveStatus::accepted, ReceiveStatus::filtered, ReceiveStatus::filtered});
}

} // namespace
