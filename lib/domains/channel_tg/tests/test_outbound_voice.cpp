/** @file test_outbound_voice.cpp What the channel does with a voice command: the note is checked, written to the
    session's outbox and sent as a voice note by TDLib's one request, the delivery is published with the note's words
    and kind and its bytes counted, the file is gone however the send ends, and every refusal is one line with nothing
    retried. The graph cases of docs/e2e/voice.md — E2E-VOICE-01..06 — are six of them, over the real channel and the
    fake client. */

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
#include <filesystem>
#include <fstream>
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
using channel_tg_test::make_voice_message;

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
/* The note of every case: sixteen bytes, so "what left the process" is a number a case can read. */
constexpr std::string_view kNote = "OGG-Opus-notes!!";
constexpr std::uint64_t kNoteBytes = 16;
/* The words no log line could carry by accident. */
constexpr std::string_view kWords = "the words no line carries";

/* The trace a case publishes its voice command under, by index: a fresh string per use, so nothing is initialised at
   static time. */
TraceId voice_trace(std::int64_t index = 0) {
    return TraceId{fmt::format("0123456789abcd{:02x}", index)};
}

/* A voice command as the tool publishes it: the words and the note, nothing else. */
ch::SendVoiceCommand voice_command(TraceId trace = voice_trace()) {
    ch::SendVoiceCommand command;
    command.trace_id = std::move(trace);
    command.chat_id = kChat;
    command.text = kWords;
    command.audio = kNote;
    return command;
}

/* The command on the bus, and the channel settled after acting on it. */
void send_voice(const Fixture& f, TraceId trace = voice_trace()) {
    f.bus->publish(voice_command(std::move(trace)));
    f.settle();
}

/* TDLib's half of a delivered note: the provisional message the send is answered with, then the final one through
   updateMessageSendSucceeded. */
void deliver_voice(const Fixture& f) {
    f.td->respond<td_api::sendMessage>(make_voice_message(kChat, -1, kServerTime));
    f.settle();
    f.td->push_update(
        td_api::make_object<td_api::updateMessageSendSucceeded>(make_voice_message(kChat, kFinalId, kServerTime), -1));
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

/* The session's outbox: where the channel writes a note for TDLib, and the one place a case looks for a file. */
std::filesystem::path outbox_of(const Fixture& f) {
    return std::filesystem::path{f.db_path} / "outbox";
}

std::size_t files_in(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return 0;
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator{dir, ec}) {
        if (entry.is_regular_file(ec)) ++count;
    }
    return count;
}

/* The local path the request's voice note is read from, empty when the request carries none. */
std::string voice_path_of(const td_api::sendMessage& send) {
    if (!send.input_message_content_ || send.input_message_content_->get_id() != td_api::inputMessageVoiceNote::ID) {
        return {};
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
    const auto& content = static_cast<const td_api::inputMessageVoiceNote&>(*send.input_message_content_);
    if (!content.voice_note_ || !content.voice_note_->voice_note_ ||
        content.voice_note_->voice_note_->get_id() != td_api::inputFileLocal::ID) {
        return {};
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — TDLib has no RTTI; the id was just checked
    return static_cast<const td_api::inputFileLocal&>(*content.voice_note_->voice_note_).path_;
}

/* What the request asks of TDLib beside the file: the duration it states and whether it carries a caption. */
struct VoiceAsk {
    std::int32_t duration = -1;
    bool captioned = true;

    [[nodiscard]] bool operator==(const VoiceAsk&) const = default;
};

VoiceAsk voice_ask_of(const td_api::sendMessage& send) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast) — the helper above established the type
    const auto& content = static_cast<const td_api::inputMessageVoiceNote&>(*send.input_message_content_);
    return VoiceAsk{content.voice_note_->duration_, content.caption_ != nullptr};
}

/* The bytes of a file, for the one assertion that reads what was written. */
std::string read_file(const std::string& path) {
    std::ifstream in{path, std::ios::binary};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/* The first Error line of a refused voice command, once checked for what every such line carries: the trace, the
   chat and the stable code. */
std::string refused_line(const LogCapture& logs, std::string_view code) {
    const auto line = logs.line_containing(spdlog::level::err, "sendVoice rejected");
    REQUIRE(line.contains("trace_id=0123456789abcd00"));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
    REQUIRE(line.contains(code));
    return line;
}

} // namespace

/* A voice command is one TDLib request — sendMessage with an inputMessageVoiceNote whose file is a path under the
   session's outbox holding the command's bytes, no caption and no stated duration — and its delivery is published
   like a text reply's: the final id, the chat, the sender and the date under the command's trace, the command's
   words as the text and the voice kind, so the store keeps what she said. The bytes are counted once, when the note
   is in the chat; the file goes once TDLib is done with it. */
TEST_CASE("channel_tg: a voice command sends the note as a voice note, and its delivery is published and counted",
          "[channel_tg][voice][log][E2E-VOICE-01]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    SentListener sent{f.bus};

    send_voice(f);

    REQUIRE(f.td->sent_function_ids() == std::vector<std::int32_t>{td_api::sendMessage::ID});
    REQUIRE(f.td->with_request<td_api::sendMessage>(
        [&](const td_api::sendMessage& send) { return send.chat_id_ == kChat && send.reply_to_ == nullptr; }));
    const auto path = f.td->collect<td_api::sendMessage>(voice_path_of);
    REQUIRE(path.size() == 1);
    REQUIRE(std::filesystem::path{path.front()}.parent_path() == outbox_of(f));
    REQUIRE(read_file(path.front()) == kNote);
    REQUIRE(f.td->collect<td_api::sendMessage>(voice_ask_of) == std::vector<VoiceAsk>{{0, false}});
    /* Nothing is counted before the outcome: a note TDLib has not confirmed is not in the chat yet. */
    REQUIRE(f.telemetry->sent().empty());
    REQUIRE(f.telemetry->generated().empty());

    deliver_voice(f);

    REQUIRE(sent.events->size() == 1);
    CHECK(sent.events->at(0).message_id == kFinalId);
    CHECK(sent.events->at(0).chat_id == kChat);
    CHECK(sent.events->at(0).sender_user_id == kSelf);
    CHECK(sent.events->at(0).trace_id == voice_trace());
    CHECK(sent.events->at(0).text == kWords);
    CHECK(sent.events->at(0).kind == MessageKind::voice);
    CHECK(sent.events->at(0).sent_at == std::chrono::sys_seconds{std::chrono::seconds{kServerTime}});
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::ok});
    REQUIRE(f.telemetry->generated() ==
            std::vector<std::pair<GeneratedMediaKind, std::uint64_t>>{{GeneratedMediaKind::audio, kNoteBytes}});
    /* The file was TDLib's only until the outcome. */
    REQUIRE(files_in(outbox_of(f)) == 0);

    /* What a line may carry of the note: its size, under the trace and the chat. Never its words or its path, at
       any level — the capture reads every level. */
    const auto line = logs.line_containing(spdlog::level::debug, "sending voice note");
    REQUIRE(line.contains("trace_id=0123456789abcd00"));
    REQUIRE(line.contains(fmt::format("chat_id={}", kChat)));
    REQUIRE(line.contains("bytes=16"));
    REQUIRE(logs.line_containing(kWords).empty());
    REQUIRE(logs.line_containing(path.front()).empty());
    REQUIRE(logs.line_containing(kNote).empty());
}

/* The note is checked before anything is written or asked of TDLib, and a refusal is the send path's own line: the
   trace, the chat and channel_send_fail, with the reason in the check's words. The cap is the one a voice note is
   admitted under on the way in. */
TEST_CASE(
    "channel_tg: an empty voice note, or one over the cap, is refused before TDLib is asked and nothing is written",
    "[channel_tg][voice][log][E2E-VOICE-02]") {
    LogCapture logs;
    /* The cap is the fixture's to set: eight bytes, so the sixteen of the case's note are over it. */
    aw::smlq_sfw::core::MediaConfig media;
    media.max_file_bytes = 8;
    Fixture f{media};
    f.authorize();
    f.td->clear_sent();

    std::string_view reason;
    SECTION("the command carries no note") {
        auto command = voice_command();
        command.audio.clear();
        reason = "the command carries no voice note";
        f.bus->publish(std::move(command));
    }
    SECTION("the note is over the cap") {
        f.bus->publish(voice_command());
        reason = "the voice note is over the cap of media.max_file_bytes";
    }
    f.settle();

    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    const auto line = refused_line(logs, "error_code=104 (channel_send_fail)");
    CHECK(line.contains(reason));
    REQUIRE(files_in(outbox_of(f)) == 0);
    REQUIRE(logs.line_containing(kWords).empty());
}

/* TDLib's refusal of the send, and an answer that is not a message at all, each end the note here: one Error line
   under the command's trace and no outcome behind it — no byte counted, no second request, and no file left in the
   outbox. The refusal alone is counted, as one error; an answer that is not a message counts nothing. */
TEST_CASE("channel_tg: a voice note TDLib refuses, or whose answer is not a message, leaves no file behind",
          "[channel_tg][voice][log][E2E-VOICE-03]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();
    SentListener sent{f.bus};

    send_voice(f);
    const auto path = f.td->collect<td_api::sendMessage>(voice_path_of);
    REQUIRE(path.size() == 1);
    REQUIRE(std::filesystem::exists(path.front()));

    SECTION("TDLib refuses the request") {
        f.td->respond<td_api::sendMessage>(td_api::make_object<td_api::error>(400, "VOICE_NOTE_INVALID"));
        f.settle();
        const auto line = refused_line(logs, "error_code=104 (channel_send_fail)");
        CHECK(line.contains("tdlib code 400 VOICE_NOTE_INVALID"));
        /* A request TDLib refused gets no outcome, so this is its only count: one error. */
        CHECK(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::error});
    }
    SECTION("the answer is not a message") {
        f.td->respond<td_api::sendMessage>(td_api::make_object<td_api::ok>());
        f.settle();
        REQUIRE(logs.line_containing(spdlog::level::err, "answered with result_id=").contains("sendVoice"));
        /* Not a refusal and not an outcome: the send simply ended here, so nothing is counted. */
        CHECK(f.telemetry->sent().empty());
        /* Nothing is in flight for it: the shutdown's first step would have nothing to wait for. */
    }

    REQUIRE(f.count_sent(td_api::sendMessage::ID) == 1);
    REQUIRE(sent.events->empty());
    REQUIRE(f.telemetry->generated().empty());
    REQUIRE(files_in(outbox_of(f)) == 0);
    REQUIRE(logs.line_containing(kWords).empty());
}

/* The same first check a text send makes: a channel that is not authorised cannot send, the command is not kept for
   later, and no note is written for a session that cannot send it. */
TEST_CASE("channel_tg: a voice command to a channel not yet authorized is refused under channel_auth_fail",
          "[channel_tg][voice][log][E2E-VOICE-04]") {
    LogCapture logs;
    Fixture f;

    send_voice(f);

    REQUIRE(f.td->sent_function_ids().empty());
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    CHECK(refused_line(logs, "error_code=100 (channel_auth_fail)").contains("not authorized"));
    REQUIRE(files_in(outbox_of(f)) == 0);
}

/* A voice note is a message in its chat as much as a text is: each one draws on the chat's message_rate bucket, the
   one past the burst is dropped by the limiter with its Warn — never queued, never retried — and the file written
   for it goes with the drop. */
TEST_CASE("channel_tg: a voice note draws on its chat's quota like a text message",
          "[channel_tg][voice][log][RULE-RATE-03][E2E-VOICE-05]") {
    LogCapture logs;
    Fixture f;
    f.authorize();
    f.td->clear_sent();

    send_voice(f, voice_trace(1));
    send_voice(f, voice_trace(2));
    send_voice(f, voice_trace(3));

    REQUIRE(f.count_sent(td_api::sendMessage::ID) == 2);
    const auto line = logs.line_containing(spdlog::level::warn, "sendVoice dropped");
    REQUIRE(line.contains("trace_id=0123456789abcd03"));
    REQUIRE(line.contains("error_code=103 (channel_rate_limit)"));
    REQUIRE(line.contains("chat quota"));
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::dropped});
    /* Two notes wait for their outcome; the third's file was removed with the drop. */
    REQUIRE(files_in(outbox_of(f)) == 2);
}

/* The shutdown's first step counts a voice note's send exactly as it counts a text's: the request still to be
   answered and the provisional message waiting for its outcome are both pending, and the close waits for them — and
   the file stays until the outcome does. */
TEST_CASE("channel_tg: stop() waits for a voice note's send to settle before the close",
          "[channel_tg][voice][lifecycle][E2E-VOICE-06]") {
    LogCapture logs;
    const auto budget = std::chrono::seconds{3};
    Fixture f{husband_config(), no_console(), [](const std::string&) -> int { return 0; }, false, budget};
    f.authorize();

    send_voice(f);
    const auto path = f.td->collect<td_api::sendMessage>(voice_path_of);
    REQUIRE(path.size() == 1);
    REQUIRE(std::filesystem::exists(path.front()));

    std::thread stopper([&f] { f.channel->stop().wait(); });
    CHECK(logs.wait_for_line(spdlog::level::info, "1 send(s) pending"));
    /* TDLib's provisional answer moves the send to the outcome queue; it is still pending, and the file stays. */
    f.td->respond<td_api::sendMessage>(make_voice_message(kChat, -1, kServerTime));
    CHECK(f.td->wait_idle(kWait));
    CHECK(f.count_sent(td_api::close::ID) == 0);
    CHECK(std::filesystem::exists(path.front()));

    /* The outcome arrives: settled, the file goes, and only now the close. */
    f.td->push_update(
        td_api::make_object<td_api::updateMessageSendSucceeded>(make_voice_message(kChat, kFinalId, kServerTime), -1));
    stopper.join();

    REQUIRE(f.count_sent(td_api::close::ID) == 1);
    REQUIRE(logs.line_containing("message send succeeded").contains("trace_id=0123456789abcd00"));
    REQUIRE(f.telemetry->sent() == std::vector<SendStatus>{SendStatus::ok});
    REQUIRE(f.telemetry->generated() ==
            std::vector<std::pair<GeneratedMediaKind, std::uint64_t>>{{GeneratedMediaKind::audio, kNoteBytes}});
    REQUIRE(files_in(outbox_of(f)) == 0);
}
