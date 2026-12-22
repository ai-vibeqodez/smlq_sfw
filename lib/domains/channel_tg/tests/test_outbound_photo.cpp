/** @file test_outbound_photo.cpp What the channel does with a photo command: the file is checked before TDLib is
    asked, the send is one request carrying the file and its caption, the delivery is published with the photo's kind
    and its bytes counted, and every refusal is one line with nothing retried. The graph cases of docs/e2e/photos.md
    — E2E-PHOTO-07..10 — are four of them, over the real channel and the fake client. */

#include "channel_fixture.hpp"

#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"

#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/subscription.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fmt/core.h>
#include <spdlog/common.h>
#include <td/telegram/td_api.h>
#include <td/telegram/td_api.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace td_api = td::td_api;
namespace ch = aw::smlq_sfw::core::channel;
using aw::smlq_sfw::core::GeneratedMediaKind;
using aw::smlq_sfw::core::MessageKind;
using aw::smlq_sfw::core::SendStatus;
using aw::smlq_sfw::core::TraceId;
using channel_tg_test::Fixture;
using channel_tg_test::LogCapture;
using channel_tg_test::make_photo_message;
using channel_tg_test::ScratchDir;

namespace {

/* The fixture's names, as declarations: the lint forbids a using-directive and the header's namespace keeps them
   out of every other includer. */
using channel_tg_test::husband_config;
using channel_tg_test::kChat;
using channel_tg_test::kSelf;
using channel_tg_test::kServerTime;
using channel_tg_test::kWait;
using channel_tg_test::no_console;

constexpr std::int64_t kFinalId = 4242;
/* The file of every case: sixteen bytes, so "what left the process" is a number a case can read. */
constexpr std::uint64_t kPhotoBytes = 16;
/* A caption no log line could carry by accident. */
constexpr std::string_view kCaption = "the caption no line carries";

/* The trace a case publishes its photo command under, by index: a fresh string per use, so nothing is initialised at
   static time. */
TraceId photo_trace(std::int64_t index = 0) {
    return TraceId{fmt::format("0123456789abcd{:02x}", index)};
}

/* A photo command as its producer publishes it: the path whole, the caption optional. */
ch::SendPhotoCommand photo_command(const std::string& path, std::optional<std::string> caption = std::nullopt,
                                   TraceId trace = photo_trace()) {
    ch::SendPhotoCommand command;
    command.trace_id = std::move(trace);
    command.chat_id = kChat;
    command.path = path;
    command.caption = std::move(caption);
    return command;
}

/* The command on the bus, and the channel settled after acting on it. */
void send_photo(const Fixture& f, const std::string& path, std::optional<std::string> caption = std::nullopt,
                TraceId trace = photo_trace()) {
    f.bus->publish(photo_command(path, std::move(caption), std::move(trace)));
    f.settle();
}

/* TDLib's half of a delivered photo: the provisional message the send is answered with, then the final one through
   updateMessageSendSucceeded. */
void deliver_photo(const Fixture& f, const std::string& caption) {
    f.td->respond<td_api::sendMessage>(make_photo_message(kChat, -1, kServerTime, caption));
    f.settle();
    f.td->push_update(td_api::make_object<td_api::updateMessageSendSucceeded>(
        make_photo_message(kChat, kFinalId, kServerTime, caption), -1));
    f.settle();
}

/* Everything the channel publishes about what it sent, read after settle(). Declared after the Fixture, so it is
   gone before the channel stops. */
struct SentListener {
    std::shared_ptr<std::vector<ch::MessageSentEvent>> events = std::make_shared<std::vector<ch::MessageSentEvent>>();
    std::optional<aw::tobus::Subscription> subscription;

    explicit SentListener(const std::shared_ptr<aw::tobus::IEventBus>& bus) {
        subscription = bus->subscribe<ch::MessageSentEvent>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [events = events](ch::MessageSentEvent evt) -> aw::tpl::threading::tasks::Task<void> {
                events->push_back(std::move(evt));
                co_return;
            });
    }
};

/* The content of a request sent as a photo, or null when the request is not one. */
const td_api::inputMessagePhoto* photo_content_of(const td_api::sendMessage& send) {
    if (!send.input_message_content_ || send.input_message_content_->get_id() != td_api::inputMessagePhoto::ID) {
        return nullptr;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
    return &static_cast<const td_api::inputMessagePhoto&>(*send.input_message_content_);
}

/* The local path the request's photo is read from, empty when the request carries none. */
std::string photo_path_of(const td_api::sendMessage& send) {
    const auto* content = photo_content_of(send);
    if (content == nullptr || !content->photo_ || !content->photo_->photo_ ||
        content->photo_->photo_->get_id() != td_api::inputFileLocal::ID) {
        return {};
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
    return static_cast<const td_api::inputFileLocal&>(*content->photo_->photo_).path_;
}

/* The caption the request carries, absent when the photo is to be sent without one. */
std::optional<std::string> photo_caption_of(const td_api::sendMessage& send) {
    const auto* content = photo_content_of(send);
    if (content == nullptr || !content->caption_) return std::nullopt;
    return content->caption_->text_;
}

/* The first Error line of a refused photo command, once checked for what every such line carries: the trace, the
   chat and the stable code. */
std::string refused_line(const LogCapture& logs, std::string_view code) {
    const auto line = logs.line_containing(spdlog::level::err, "sendPhoto rejected");
    REQUIRE(line.contains("trace_id=0123456789abcd00"));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
    REQUIRE(line.contains(code));
    return line;
}

} // namespace

/* A photo command is one TDLib request — sendMessage with the file by its local path and the caption under the photo
   — and its delivery is published like a text reply's: the final id, the chat, the sender and the date under the
   command's trace, the caption as the text and the photo's kind, so the store keeps a photo and not an empty turn.
   The bytes are counted once, when the picture is in the chat. */
TEST_CASE("channel_tg: a photo command sends the file as a photo, and its delivery is published and counted",
          "[channel_tg][photo][log][E2E-PHOTO-07]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    SentListener sent{f.bus};
    const ScratchDir dir{"smlq_channel_tg_photo_sent"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    send_photo(f, file.string(), std::string{kCaption});

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::sendMessage::ID});
    REQUIRE(f.td->with_request<td_api::sendMessage>(
        [&](const td_api::sendMessage& send) { return send.chat_id_ == kChat && send.reply_to_ == nullptr; }));
    REQUIRE(f.td->collect<td_api::sendMessage>(photo_path_of) == std::vector<std::string>{file.string()});
    REQUIRE(f.td->collect<td_api::sendMessage>(photo_caption_of) ==
            std::vector<std::optional<std::string>>{std::string{kCaption}});
    /* Nothing is counted before the outcome: a photo TDLib has not confirmed is not in the chat yet. */
    REQUIRE(f.telemetry->sent().empty());
    REQUIRE(f.telemetry->generated().empty());

    deliver_photo(f, std::string{kCaption});

    REQUIRE(sent.events->size() == 1);
    CHECK(sent.events->at(0).message_id == kFinalId);
    CHECK(sent.events->at(0).chat_id == kChat);
    CHECK(sent.events->at(0).sender_user_id == kSelf);
    CHECK(sent.events->at(0).trace_id == photo_trace());
    CHECK(sent.events->at(0).text == kCaption);
    CHECK(sent.events->at(0).kind == MessageKind::image);
    CHECK(sent.events->at(0).sent_at == std::chrono::sys_seconds{std::chrono::seconds{kServerTime}});
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::ok});
    REQUIRE(f.telemetry->generated() ==
            std::vector<std::pair<GeneratedMediaKind, std::uint64_t>>{{GeneratedMediaKind::image, kPhotoBytes}});

    /* What a line may carry of the file: its size, under the trace and the chat. Never its path or its caption, at
       any level — the capture reads every level. */
    const auto line = logs.line_containing(spdlog::level::debug, "sending photo");
    REQUIRE(line.contains("trace_id=0123456789abcd00"));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
    REQUIRE(line.contains("bytes=16"));
    REQUIRE(logs.line_containing("smlq_channel_tg_photo_sent").empty());
    REQUIRE(logs.line_containing(kCaption).empty());
}

/* No caption is TDLib's null, and the delivered photo is published with no text under its kind: the stored turn then
   reads as a photo and not as something she typed. */
TEST_CASE("channel_tg: a photo with no caption is sent without one and delivered with an empty text",
          "[channel_tg][photo]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    SentListener sent{f.bus};
    const ScratchDir dir{"smlq_channel_tg_photo_bare"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    send_photo(f, file.string());

    REQUIRE(f.td->collect<td_api::sendMessage>(photo_path_of) == std::vector<std::string>{file.string()});
    REQUIRE(f.td->collect<td_api::sendMessage>(photo_caption_of) ==
            std::vector<std::optional<std::string>>{std::nullopt});
    deliver_photo(f, "");
    REQUIRE(sent.events->size() == 1);
    CHECK(sent.events->at(0).text.empty());
    CHECK(sent.events->at(0).kind == MessageKind::image);
    REQUIRE(f.telemetry->generated() ==
            std::vector<std::pair<GeneratedMediaKind, std::uint64_t>>{{GeneratedMediaKind::image, kPhotoBytes}});
}

/* The file is checked before anything is asked of TDLib, and a refusal is the send path's own line: the trace, the
   chat and channel_send_fail, with the reason in the validation's words and never the path. */
TEST_CASE(
    "channel_tg: a photo whose file is missing, not a regular file or over the cap is refused before TDLib is asked",
    "[channel_tg][photo][log][RULE-CONTENT-06][E2E-PHOTO-08]") {
    LogCapture logs;
    /* The cap is the fixture's to set: eight bytes, so the sixteen of the case's file are over it. */
    aw::smlq_sfw::core::MediaConfig media;
    media.max_image_bytes = 8;
    Fixture f{media};
    f.authorize();
    f.td->clear_sent();
    const ScratchDir dir{"smlq_channel_tg_photo_refused"};

    std::string path;
    std::string_view reason;
    SECTION("the command names no file") {
        reason = "the command names no file";
    }
    SECTION("the file is missing") {
        path = dir.missing("never-written.png");
        reason = "no file at the path the command names";
    }
    SECTION("the path is not a regular file") {
        path = dir.dir();
        reason = "the path the command names is not a regular file";
    }
    SECTION("the file is over the cap") {
        path = dir.write("photo.png", kPhotoBytes).string();
        reason = "the file is over the cap of media.max_image_bytes";
    }

    send_photo(f, path);

    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    const auto line = refused_line(logs, "error_code=104 (channel_send_fail)");
    CHECK(line.contains(reason));
    REQUIRE(logs.line_containing("smlq_channel_tg_photo_refused").empty());
}

/* TDLib's refusal of the send — a file it will not take, a caption it will not hold — and a send that fails on its
   way are each one Error line under the command's trace: nothing is published, no byte is counted, and no second
   request is made, because a second one would be a second photo. */
TEST_CASE("channel_tg: a photo TDLib refuses, or that fails to send, is one Error and is never retried",
          "[channel_tg][photo][log][RULE-CONTENT-06][E2E-PHOTO-09]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    SentListener sent{f.bus};
    const ScratchDir dir{"smlq_channel_tg_photo_failed"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    send_photo(f, file.string(), std::string{kCaption});

    SECTION("TDLib refuses the request") {
        f.td->respond<td_api::sendMessage>(td_api::make_object<td_api::error>(400, "Can't find real file path"));
        f.settle();
        const auto line = refused_line(logs, "error_code=104 (channel_send_fail)");
        CHECK(line.contains("tdlib code 400 Can't find real file path"));
        /* A request TDLib refused gets no outcome, so this is its only count: one error, as the failed outcome
           below is one. */
        CHECK(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }
    SECTION("the send fails on its way") {
        f.td->respond<td_api::sendMessage>(make_photo_message(kChat, -1, kServerTime, std::string{kCaption}));
        f.settle();
        f.td->push_update(td_api::make_object<td_api::updateMessageSendFailed>(
            make_photo_message(kChat, -1, kServerTime, std::string{kCaption}), -1,
            td_api::make_object<td_api::error>(400, "SEND_FAILED")));
        f.settle();
        const auto line = logs.line_containing(spdlog::level::err, "message send failed");
        CHECK(line.contains("trace_id=0123456789abcd00"));
        CHECK(line.contains("error_code=104 (channel_send_fail)"));
        CHECK(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }

    REQUIRE(f.count_sent(td_api::sendMessage::ID) == 1);
    REQUIRE(sent.events->empty());
    REQUIRE(f.telemetry->generated().empty());
    REQUIRE(logs.line_containing(kCaption).empty());
}

/* The same first check a text send makes: a channel that is not authorised cannot send, and the command is not
   kept for later — the publisher is gone by the time the session is ready. */
TEST_CASE("channel_tg: a photo command to a channel not yet authorized is refused under channel_auth_fail",
          "[channel_tg][photo][log][RULE-CONTENT-04][E2E-PHOTO-10]") {
    LogCapture logs;
    Fixture f;
    const ScratchDir dir{"smlq_channel_tg_photo_unauthorized"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    send_photo(f, file.string());

    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    CHECK(refused_line(logs, "error_code=100 (channel_auth_fail)").contains("not authorized"));
}

/* A photo is a message in its chat as much as a text is: each one draws on the chat's message_rate bucket, and the
   one past the burst is dropped by the limiter with its Warn — never queued, never retried. */
TEST_CASE("channel_tg: a photo draws on its chat's quota like a text message",
          "[channel_tg][photo][log][RULE-RATE-03]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    const ScratchDir dir{"smlq_channel_tg_photo_quota"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    send_photo(f, file.string(), std::nullopt, photo_trace(1));
    send_photo(f, file.string(), std::nullopt, photo_trace(2));
    send_photo(f, file.string(), std::nullopt, photo_trace(3));

    REQUIRE(f.count_sent(td_api::sendMessage::ID) == 2);
    const auto line = logs.line_containing(spdlog::level::warn, "sendPhoto dropped");
    REQUIRE(line.contains("trace_id=0123456789abcd03"));
    REQUIRE(line.contains("error_code=103 (channel_rate_limit)"));
    REQUIRE(line.contains("chat quota"));
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
}

/* The subscription is cancelled first thing in stop(), so a command the root's last drain still delivers is not
   sent: the close is the one request stop() itself makes. */
TEST_CASE("channel_tg: a photo command published after stop() began never reaches the client",
          "[channel_tg][photo][lifecycle]") {
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    const ScratchDir dir{"smlq_channel_tg_photo_late"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    f.channel->stop().wait();
    /* Not settle(): the loop that would report itself idle is gone with the channel. */
    f.bus->publish(photo_command(file.string()));
    f.bus->drain().wait();

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::close::ID});
}

/* The shutdown's first step counts a photo's send exactly as it counts a text's: the request still to be answered
   and the provisional message waiting for its outcome are both pending, and the close waits for them. */
TEST_CASE("channel_tg: stop() waits for a photo's send to settle before the close", "[channel_tg][photo][lifecycle]") {
    LogCapture logs;
    const auto budget = std::chrono::seconds{3};
    Fixture f{husband_config(), no_console(), [](const std::string&) -> int { return 0; }, false, budget};
    f.authorize();
    const ScratchDir dir{"smlq_channel_tg_photo_stopping"};
    const auto file = dir.write("photo.png", kPhotoBytes);

    send_photo(f, file.string());
    REQUIRE(f.count_sent(td_api::sendMessage::ID) == 1);

    std::thread stopper([&f] { f.channel->stop().wait(); });
    CHECK(logs.wait_for_line(spdlog::level::info, "1 send(s) pending"));
    /* TDLib's provisional answer moves the send to the outcome queue; it is still pending. */
    f.td->respond<td_api::sendMessage>(make_photo_message(kChat, -1, kServerTime, ""));
    CHECK(f.td->wait_idle(kWait));
    CHECK(f.count_sent(td_api::close::ID) == 0);

    /* The outcome arrives: settled, and only now the close. */
    f.td->push_update(td_api::make_object<td_api::updateMessageSendSucceeded>(
        make_photo_message(kChat, kFinalId, kServerTime, ""), -1));
    stopper.join();

    REQUIRE(f.count_sent(td_api::close::ID) == 1);
    REQUIRE(logs.line_containing("message send succeeded").contains("trace_id=0123456789abcd00"));
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::ok});
    REQUIRE(f.telemetry->generated() ==
            std::vector<std::pair<GeneratedMediaKind, std::uint64_t>>{{GeneratedMediaKind::image, kPhotoBytes}});
}
