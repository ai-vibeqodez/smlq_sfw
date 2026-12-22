/** @file test_outbound.cpp What the channel sends: sendMessage, the 4096 split, refusals, outcomes */

#include "channel_fixture.hpp"
#include "outbound/outbound_text.hpp"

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
namespace ch = aw::smlq_sfw::core::channel;
using aw::smlq_sfw::core::SendStatus;
using aw::smlq_sfw::core::TraceId;
using aw::smlq_sfw::core::channel::Attachment;
using aw::smlq_sfw::core::channel::MediaKind;
using aw::smlq_sfw::core::channel::OutgoingMessage;
using aw::smlq_sfw::core::channel::SendMessageCommand;
using aw::smlq_sfw::core::channel::SetReactionCommand;

namespace {

/* The fixture's names, as declarations: the lint forbids a using-directive and the header's namespace keeps them
   out of every other includer. */
using aw::smlq_sfw::channel_tg::kMaxMessageTextLength;
using channel_tg_test::code_points;
using channel_tg_test::Fixture;
using channel_tg_test::kAstral;
using channel_tg_test::kChat;
using channel_tg_test::kLimit;
using channel_tg_test::kSelf;
using channel_tg_test::kTwoByte;
using channel_tg_test::LogCapture;
using channel_tg_test::reply_of;
using channel_tg_test::text_of;

/* The outbound half of the adapter acts on a real account: chat, text and reply target are asserted exactly. */
TEST_CASE("channel_tg: send builds sendMessage with chat and text, no reply", "[channel_tg][send]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    OutgoingMessage m;
    m.chat_id = kChat;
    m.text = "plain";
    f.send(std::move(m));

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::sendMessage::ID});
    REQUIRE(f.td->with_request<td_api::sendMessage>([&](const td_api::sendMessage& s) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; other content fails
        const auto& text = static_cast<const td_api::inputMessageText&>(*s.input_message_content_);
        return s.chat_id_ == kChat && text.text_->text_ == "plain" && s.reply_to_ == nullptr;
    }));
}

TEST_CASE("channel_tg: send with reply_to_message_id targets that message", "[channel_tg][send]") {
    Fixture f;
    f.authorize();

    OutgoingMessage m;
    m.chat_id = kChat;
    m.text = "answer";
    m.reply_to_message_id = 9;
    f.send(std::move(m));

    REQUIRE(f.td->with_request<td_api::sendMessage>([&](const td_api::sendMessage& s) {
        if (!s.reply_to_ || s.reply_to_->get_id() != td_api::inputMessageReplyToMessage::ID) return false;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI
        return static_cast<const td_api::inputMessageReplyToMessage&>(*s.reply_to_).message_id_ == 9;
    }));
}

/* Telegram's limits are enforced where they are known, at the send boundary, for every publisher — and a command
   that cannot be sent as asked never reaches TDLib in part. */
TEST_CASE("channel_tg: an empty text is rejected before it reaches TDLib", "[channel_tg][send][log][RULE-CONTENT-01]") {
    LogCapture logs;
    Fixture f;

    OutgoingMessage m;
    m.chat_id = kChat;
    m.reply_to_message_id = 9;
    f.send(std::move(m));
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    const auto line = logs.line_containing(spdlog::level::err, "sendMessage rejected");
    REQUIRE(line.contains("trace_id=0123456789abcdef"));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
    REQUIRE(line.contains("error_code=104 (channel_send_fail)"));
    REQUIRE(line.contains("empty text"));

    SECTION("also once authorized") {
        f.authorize();
        f.td->clear_sent();
        OutgoingMessage again;
        again.chat_id = kChat;
        again.text = "";
        f.send(std::move(again));
        REQUIRE(f.td->sent_function_ids().empty());
        REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped, SendStatus::dropped});
    }
}

TEST_CASE("channel_tg: a send with attachments is rejected whole, never sent without them",
          "[channel_tg][send][log][RULE-CONTENT-02]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    OutgoingMessage m;
    m.chat_id = kChat;
    m.text = "look";
    m.attachments.push_back(Attachment{.kind = MediaKind::photo, .unique_id = {}, .data = "/tmp/cat.jpg"});
    f.send(std::move(m));
    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    const auto line = logs.line_containing(spdlog::level::err, "sendMessage rejected");
    REQUIRE(line.contains("trace_id=0123456789abcdef"));
    REQUIRE(line.contains("error_code=104 (channel_send_fail)"));
    REQUIRE(line.contains("1 attachment(s)"));
}

/* Pins the number docs/EVENT_FLOW.md states: "a text over Telegram's 4096-character limit is sent as
   consecutive messages cut on a character boundary". It is Telegram's published limit (TDLib's
   message_text_length_max option), not ours, so this case is a change alarm, not a tuning knob. Change both, in one
   commit. */
TEST_CASE("channel_tg: the split limit is Telegram's 4096, not a setting", "[channel_tg][unit][RULE-CONTENT-03]") {
    STATIC_REQUIRE(kMaxMessageTextLength == 4096);
}

/* A text within Telegram's limit is one message, untouched. */
TEST_CASE("channel_tg: a text of exactly 4096 characters is sent as one message",
          "[channel_tg][send][RULE-CONTENT-03]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    OutgoingMessage m;
    m.chat_id = kChat;
    m.text = std::string(kLimit, 'a');
    f.send(std::move(m));
    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::sendMessage::ID});
    REQUIRE(f.td->collect<td_api::sendMessage>(text_of) == std::vector<std::string>{std::string(kLimit, 'a')});
}

/* Over the limit the text goes out as consecutive messages: nothing lost, nothing repeated, every part within the
   limit, and the cut never inside a character. */
TEST_CASE("channel_tg: a text over Telegram's limit is split into consecutive messages",
          "[channel_tg][send][RULE-CONTENT-03]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    /* Sends `text` and returns the parts, after checking what every split must preserve. */
    const auto parts_of = [&](std::string text) {
        OutgoingMessage m;
        m.chat_id = kChat;
        m.text = text;
        f.send(std::move(m));
        auto parts = f.td->collect<td_api::sendMessage>(text_of);
        std::string joined;
        for (const auto& part : parts) {
            REQUIRE(!part.empty());
            REQUIRE(code_points(part) <= kLimit);
            joined += part;
        }
        REQUIRE(joined == text);
        REQUIRE(std::ranges::all_of(
            f.td->collect<td_api::sendMessage>([](const td_api::sendMessage& s) { return s.chat_id_; }),
            [](std::int64_t chat) { return chat == kChat; }));
        return parts;
    };

    SECTION("4097 characters: 4096 and 1") {
        REQUIRE(parts_of(std::string(kLimit + 1, 'a')) ==
                std::vector<std::string>{std::string(kLimit, 'a'), std::string(1, 'a')});
    }
    SECTION("a two-byte character at the cut stays whole") {
        /* 4095 a's and é make exactly 4096 characters — 4097 bytes; the cut falls after é, not inside it. */
        REQUIRE(parts_of(std::string(kLimit - 1, 'a') + std::string(kTwoByte) + "b") ==
                std::vector<std::string>{std::string(kLimit - 1, 'a') + std::string(kTwoByte), "b"});
    }
    SECTION("an astral character counts as the two UTF-16 units Telegram counts") {
        /* 4095 a's and U+1F600 would be 4097 units, so the emoji opens the second part. */
        REQUIRE(parts_of(std::string(kLimit - 1, 'a') + std::string(kAstral) + "b") ==
                std::vector<std::string>{std::string(kLimit - 1, 'a'), std::string(kAstral) + "b"});
    }
    SECTION("all multi-byte: 4096 of them, then one more") {
        std::string text;
        for (std::size_t i = 0; i <= kLimit; ++i)
            text += kTwoByte;
        std::string full;
        for (std::size_t i = 0; i < kLimit; ++i)
            full += kTwoByte;
        REQUIRE(parts_of(text) == std::vector<std::string>{full, std::string(kTwoByte)});
    }
}

/* The echo of a message at the limit is "Echo: " plus 4096 characters — the shape Telegram refused every time.
   It goes out as two messages, the first the reply, and the husband reads it whole. */
TEST_CASE("channel_tg: the echo of a 4096-character message is delivered whole",
          "[channel_tg][send][log][RULE-CONTENT-03]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    OutgoingMessage m;
    m.chat_id = kChat;
    m.text = "Echo: " + std::string(kLimit, 'a');
    m.reply_to_message_id = 9;
    f.send(std::move(m));

    REQUIRE(f.td->collect<td_api::sendMessage>(text_of) ==
            std::vector<std::string>{"Echo: " + std::string(kLimit - 6, 'a'), std::string(6, 'a')});
    REQUIRE(f.td->collect<td_api::sendMessage>(reply_of) == std::vector<std::optional<std::int64_t>>{9, std::nullopt});
    const auto line = logs.line_containing(spdlog::level::debug, "sending in 2 parts");
    REQUIRE(line.contains("trace_id=0123456789abcdef"));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
}

TEST_CASE("channel_tg: send_typing sends a typing action to the chat", "[channel_tg][send]") {
    Fixture f;
    f.authorize();

    f.send_typing(kChat);

    REQUIRE(f.td->with_request<td_api::sendChatAction>([&](const td_api::sendChatAction& a) {
        return a.chat_id_ == kChat && a.action_ && a.action_->get_id() == td_api::chatActionTyping::ID;
    }));
}

/* The subscriptions are the only way in, and stop() cancels them before anything else: a command that a late Brain
   task publishes during shutdown must not be queued on a client whose receive loop is already gone. The close is
   the one request stop() itself makes. */
TEST_CASE("channel_tg: a command published after stop() began never reaches the client", "[channel_tg][send]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    f.channel->stop().wait();
    f.bus->publish(SendMessageCommand{
        "0123456789abcdef",
        OutgoingMessage{.chat_id = kChat, .text = "late", .reply_to_message_id = std::nullopt, .attachments = {}}});
    f.bus->drain().wait();

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::close::ID});
    /* The destructor's stop() is a logged no-op; the channel is already down. */
}

/* A rejected request is attributed to the command that caused it: kind, trace, chat and the core code are in one
   Error line, and a flood wait is named as such. A send TDLib refused gets no outcome, so that line is where it is
   counted: once, as an error — a 429 included, beside its flood wait. */
TEST_CASE("channel_tg: a rejected sendMessage is logged with its trace, chat and code",
          "[channel_tg][send][log][RULE-CONTENT-06][RULE-RATE-06]") {
    LogCapture logs;
    Fixture f;
    f.authorize();

    SECTION("a refused send") {
        f.send_x(); /* trace 0123456789abcdef to kChat */
        f.td->respond<td_api::sendMessage>(td_api::make_object<td_api::error>(403, "CHAT_WRITE_FORBIDDEN"));
        f.settle();
        const auto line = logs.line_containing("sendMessage rejected");
        REQUIRE(line.contains("trace_id=0123456789abcdef"));
        REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
        REQUIRE(line.contains("error_code=104 (channel_send_fail)"));
        REQUIRE(line.contains("tdlib code 403 CHAT_WRITE_FORBIDDEN"));
        REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }
    SECTION("a flood wait on a send") {
        f.send_x();
        f.td->respond<td_api::sendMessage>(td_api::make_object<td_api::error>(429, "Too Many Requests: retry after 7"));
        f.settle();
        REQUIRE(logs.line_containing("sendMessage rejected").contains("error_code=103 (channel_rate_limit)"));
        REQUIRE(logs.line_containing("flood-wait on sendMessage").contains("retry after 7"));
        REQUIRE(f.telemetry->flood_wait_count() == 1);
        REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }
}

/* The outcome of a sent message arrives later as an update keyed by the provisional message sendMessage answered
   with; the trace the command carried is what the outcome is logged under, for success and failure alike. */
TEST_CASE("channel_tg: a delivery outcome is logged under the trace it was sent with",
          "[channel_tg][send][log][RULE-CONTENT-06]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    /* Sends one message under `trace` and answers the sendMessage with a provisional message, as TDLib does. */
    const auto send_and_answer = [&](TraceId trace, std::int64_t provisional_id) {
        OutgoingMessage m;
        m.chat_id = kChat;
        m.text = "x";
        f.send(std::move(m), std::move(trace));
        auto provisional = f.make_msg(kChat, kSelf, "x", true);
        provisional->id_ = provisional_id;
        f.td->respond<td_api::sendMessage>(std::move(provisional));
        f.settle();
    };

    SECTION("updateMessageSendFailed") {
        send_and_answer("feedfacefeedface", -1);
        f.td->push_update(td_api::make_object<td_api::updateMessageSendFailed>(
            f.make_msg(kChat, kSelf, "x", true), -1, td_api::make_object<td_api::error>(400, "SEND_FAILED")));
        f.settle();
        const auto line = logs.line_containing("message send failed");
        REQUIRE(line.contains("trace_id=feedfacefeedface"));
        REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
        REQUIRE(line.contains("error_code=104 (channel_send_fail)"));
        REQUIRE(line.contains("tdlib code 400 SEND_FAILED"));
        REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }
    SECTION("updateMessageSendSucceeded") {
        send_and_answer("feedfacefeedface", -1);
        f.td->push_update(
            td_api::make_object<td_api::updateMessageSendSucceeded>(f.make_msg(kChat, kSelf, "x", true), -1));
        f.settle();
        REQUIRE(logs.line_containing("message send succeeded").contains("trace_id=feedfacefeedface"));
        REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::ok});
    }
    SECTION("an outcome without a provisional answer has no trace, but is counted") {
        f.td->push_update(td_api::make_object<td_api::updateMessageSendFailed>(
            f.make_msg(kChat, kSelf, "x", true), -5, td_api::make_object<td_api::error>(400, "SEND_FAILED")));
        f.settle();
        REQUIRE(logs.line_containing("message send failed").contains("trace_id= error_code="));
        REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }
}

/* The send outcome is the only place the bot's own message id and date exist: Memory stores a delivered reply under
   the id Telegram assigned it, so the fact carries the id, the chat, the sender and the final text under the trace
   the command was sent with. */
TEST_CASE("channel_tg: a delivered message publishes MessageSentEvent with its Telegram id",
          "[channel_tg][send][RULE-MEMORY-01]") {
    Fixture f;
    f.authorize();
    auto delivered = std::make_shared<std::vector<ch::MessageSentEvent>>();
    auto subscription = f.bus->subscribe<ch::MessageSentEvent>(
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
        [delivered](ch::MessageSentEvent evt) -> aw::tpl::threading::tasks::Task<void> {
            delivered->push_back(std::move(evt));
            co_return;
        });

    f.send_x();
    auto provisional = f.make_msg(kChat, kSelf, "x", true);
    provisional->id_ = -1;
    f.td->respond<td_api::sendMessage>(std::move(provisional));
    f.settle();
    auto final_message = f.make_msg(kChat, kSelf, "the reply", true);
    const auto final_id = final_message->id_;
    f.td->push_update(td_api::make_object<td_api::updateMessageSendSucceeded>(std::move(final_message), -1));
    f.settle();

    REQUIRE(delivered->size() == 1);
    REQUIRE(delivered->at(0).message_id == final_id);
    REQUIRE(delivered->at(0).chat_id == kChat);
    REQUIRE(delivered->at(0).sender_user_id == kSelf);
    REQUIRE(delivered->at(0).trace_id == "0123456789abcdef");
    REQUIRE(delivered->at(0).text == "the reply");
}

TEST_CASE("channel_tg: send outcomes are counted", "[channel_tg][telemetry]") {
    Fixture f;
    f.send_x(); /* not authorized */
    f.td->push_update(td_api::make_object<td_api::updateMessageSendSucceeded>(nullptr, 1));
    f.td->push_update(td_api::make_object<td_api::updateMessageSendFailed>(
        nullptr, 2, td_api::make_object<td_api::error>(400, "bad")));
    f.settle();
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped, SendStatus::ok, SendStatus::error});
}

} // namespace

/* The one expressive action: the command names the chat, the message and the emoji, and TDLib is asked for exactly
   that. A reaction replaces the message's whole reaction set with the one the command carries. */
TEST_CASE("channel_tg: a reaction command sends setMessageReactions for that chat and message",
          "[channel_tg][send][RULE-ACCESS-09]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    f.react(kChat, 77, "\xF0\x9F\x91\x8D");

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::setMessageReactions::ID});
    REQUIRE(f.td->with_request<td_api::setMessageReactions>([](const td_api::setMessageReactions& request) {
        if (request.chat_id_ != kChat || request.message_id_ != 77) return false;
        if (request.reaction_types_.size() != 1 || request.reaction_types_.front() == nullptr) return false;
        if (request.reaction_types_.front()->get_id() != td_api::reactionTypeEmoji::ID) return false;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
        const auto& reaction = static_cast<const td_api::reactionTypeEmoji&>(*request.reaction_types_.front());
        return reaction.emoji_ == "\xF0\x9F\x91\x8D" && !request.is_big_;
    }));
}

TEST_CASE("channel_tg: a reaction published after stop() began never reaches the client", "[channel_tg][send]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    /* The subscription is cancelled first thing in stop(), so a command the drain still delivers is not sent. */
    f.channel->stop().wait();
    f.bus->publish(SetReactionCommand{"0123456789abcdef", kChat, 77, "\xE2\x9D\xA4"});
    f.bus->drain().wait();

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::close::ID});
}
