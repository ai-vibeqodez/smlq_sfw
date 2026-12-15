/** @file test_live_reply.cpp the reply read as it is written: the piece that leaves while the stream is still open,
    the forty-character gate, one typing indicator and one pause per later piece, one send per piece and no edit, the
    fallback before the first piece, the stop after it, the cancelled stream, the setting switched off, and the turns
    that are asked whole and cut the same way. The three E2E-LIVE cases run here in the e2e binary: the real pipeline
    over the scripted model, as the lane and memory cases do */

#include "live_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace brain = aw::smlq_sfw::brain;
namespace btesting = aw::smlq_sfw::brain::testing;
namespace core = aw::smlq_sfw::core;
namespace live = aw::smlq_sfw::brain::testing::live;

namespace {

using live::any_line_containing;
using live::asked_at;
using live::asked_count;
using live::fixed;
using live::inbound;
using live::kFirst;
using live::kFirstPiece;
using live::kSecond;
using live::kSecondPiece;
using live::kWhole;
using live::LongAfterTheFirstDelay;
using live::proactive;
using live::Rig;
using live::Run;
using live::SuspendingSleep;
using live::texts;
using live::TooledExecutor;
using live::turn_trace;

} // namespace

/* Pins RULE-CONTENT-09: the first piece is on the bus while the stream is still open — after its sentence ended and
   the blank that follows it arrived, not before — and every later piece has one typing indicator and one pause in
   front of it. One send per piece, each the reply to the same message under the turn's trace; there is no command
   to edit a message with, so nothing can be edited and nothing is sent twice. */
TEST_CASE("brain: a reply is sent piece by piece while it is still being written",
          "[brain][live][RULE-CONTENT-09][e2e][E2E-LIVE-01]") {
    btesting::LogCapture logs;
    Rig r;
    r.llm->deltas = texts({kFirst, kSecond, "Tail."});
    Run run(r.handler(r.sleep, fixed(std::chrono::milliseconds{1500})), inbound(5, "hello"));

    REQUIRE(btesting::wait_until([&] { return r.llm->written == 1; }));
    REQUIRE(r.cap->sent() == 0); /* the end of what arrived is not a cut yet */
    r.llm->released = 1;
    REQUIRE(btesting::wait_until([&] { return r.cap->sent() == 1; }));
    /* While it is written: the stream has handed over two deltas and is held before the third. */
    REQUIRE(r.llm->written == 2);
    REQUIRE(r.llm->released == 1);
    REQUIRE(r.cap->texts() == texts({kFirstPiece}));
    REQUIRE(r.cap->typed() == 1);       /* the burst's own indicator, before the first piece */
    REQUIRE(asked_count(r.sleep) == 1); /* and the burst's own pause */

    r.llm->released = 2;
    REQUIRE(btesting::wait_until([&] { return r.cap->sent() == 2; }));
    REQUIRE(r.cap->texts() == texts({kFirstPiece, kSecondPiece}));
    REQUIRE(r.cap->typed() == 2);
    REQUIRE(asked_count(r.sleep) == 2);

    r.llm->released = 3;
    run.finish();
    r.bus->drain().wait();

    REQUIRE(r.cap->texts() == texts({kFirstPiece, kSecondPiece, "Tail."})); /* the remainder is the last piece */
    REQUIRE(r.cap->typed() == 3);
    REQUIRE(asked_count(r.sleep) == 3); /* one presence pause, then one pause per later piece */
    REQUIRE(asked_at(r.sleep, 0) == std::chrono::milliseconds{1500});
    REQUIRE(asked_at(r.sleep, 1) == std::chrono::milliseconds{1500});
    REQUIRE(asked_at(r.sleep, 2) == std::chrono::milliseconds{1500});
    {
        std::scoped_lock lock(r.cap->mu);
        for (const auto& message : r.cap->msgs) {
            REQUIRE(message.message.chat_id == 77);
            REQUIRE(message.message.reply_to_message_id == core::MessageId{5});
            REQUIRE(message.trace_id == turn_trace());
        }
        for (const auto& typing : r.cap->typing)
            REQUIRE(typing.trace_id == turn_trace());
    }
    REQUIRE(r.llm->streams == 1);
    REQUIRE(r.llm->generates == 0);  /* the reply was never asked whole */
    REQUIRE(r.llm->mood_calls == 1); /* the tails follow a reply that went out */
    REQUIRE(r.telemetry->chunks.at(0) == 3);
    REQUIRE(r.telemetry->chunks.at(1) == 0);
    REQUIRE(r.telemetry->chunks.at(2) == 0);
    REQUIRE(r.telemetry->stream_failures == 0);
    REQUIRE(r.telemetry->first_tokens == 1);
    REQUIRE(any_line_containing(logs, "brain: reply delivered").contains("pieces=3 status=ok"));
}

/* The forty-character gate: short sentences are held until the text behind them reaches the minimum, and whatever the
   reply ends with goes as one last piece. */
TEST_CASE("brain: a sentence under forty characters waits for the next one before it is sent",
          "[brain][live][RULE-CONTENT-09]") {
    Rig r;
    r.llm->deltas = texts({"Da. ", "Net. ", "Tak. ", "A tail long enough to be sent on its own."});
    Run run(r.handler(r.sleep, fixed(std::chrono::milliseconds{1500})), inbound(5, "hello"));
    for (int released = 0; released < 3; ++released) {
        REQUIRE(btesting::wait_until([&] { return r.llm->written == released + 1; }));
        r.llm->released = released + 1;
    }
    REQUIRE(btesting::wait_until([&] { return r.llm->written == 4; }));
    REQUIRE(r.cap->sent() == 0); /* 3, 7 and 11 characters: each end confirmed, none over forty */
    r.llm->released = 4;
    run.finish();
    r.bus->drain().wait();

    REQUIRE(r.cap->texts() == texts({"Da. Net. Tak. A tail long enough to be sent on its own."}));
    REQUIRE(r.cap->typed() == 1);
    REQUIRE(asked_count(r.sleep) == 1);
    REQUIRE(r.telemetry->chunks.at(0) == 1);
}

/* A stream that fails before its first piece is the failed generation it is: the fixed fallback, once, under the
   trace — and the partial text is neither sent nor logged. */
TEST_CASE("brain: a stream that fails before its first piece publishes the fallback",
          "[brain][live][RULE-CONTENT-09][e2e][E2E-LIVE-02]") {
    btesting::LogCapture logs;
    Rig r;
    r.llm->deltas = texts({"An unfinished reply the stream dropped"});
    r.llm->fail_with = core::ErrorCode::llm_stream_timeout;
    Run run(r.handler(r.sleep, fixed(std::chrono::milliseconds{1500})), inbound(5, "hello"));
    REQUIRE(btesting::wait_until([&] { return r.llm->written == 1; }));
    r.llm->released = 1;
    run.finish();
    r.bus->drain().wait();

    REQUIRE(r.cap->texts() == texts({brain::TurnPipeline::kFallbackReply}));
    REQUIRE(r.cap->typed() == 1);
    REQUIRE(asked_count(r.sleep) == 1);
    REQUIRE(r.llm->mood_calls == 0); /* a failed generation is not asked again */
    REQUIRE(r.telemetry->chunks.at(1) == 1);
    REQUIRE(r.telemetry->chunks.at(0) == 0);
    REQUIRE(r.telemetry->stream_failures == 1);
    REQUIRE_FALSE(logs.line_containing(spdlog::level::err, "brain: llm failed").empty());
    REQUIRE(any_line_containing(logs, "brain: reply delivered").contains("pieces=1 status=fallback"));
    REQUIRE(any_line_containing(logs, "An unfinished reply").empty());
}

/* After its first piece a failed stream stops: what went out was whole sentences and stays, the unsent tail is
   dropped, and no fallback follows a reply the husband already started reading. */
TEST_CASE("brain: a stream that fails after its first piece stops and sends no tail",
          "[brain][live][RULE-CONTENT-09][e2e][E2E-LIVE-03]") {
    btesting::LogCapture logs;
    Rig r;
    r.llm->deltas = texts({kFirst, "An unfinished second sentence that was being written"});
    r.llm->fail_with = core::ErrorCode::llm_timeout;
    Run run(r.handler(r.sleep, fixed(std::chrono::milliseconds{1500})), inbound(5, "hello"));
    REQUIRE(btesting::wait_until([&] { return r.llm->written == 1; }));
    r.llm->released = 1;
    REQUIRE(btesting::wait_until([&] { return r.cap->sent() == 1; }));
    r.llm->released = 2;
    run.finish();
    r.bus->drain().wait();

    REQUIRE(r.cap->texts() == texts({kFirstPiece}));
    REQUIRE(r.cap->typed() == 1); /* nothing waited behind the first piece */
    REQUIRE(asked_count(r.sleep) == 1);
    REQUIRE(r.llm->mood_calls == 0);
    REQUIRE(r.telemetry->chunks.at(0) == 1);
    REQUIRE(r.telemetry->chunks.at(1) == 0);
    REQUIRE(r.telemetry->stream_failures == 1);
    const auto warn = logs.line_containing(spdlog::level::warn, "brain: reply stopped");
    REQUIRE_FALSE(warn.empty());
    REQUIRE(warn.contains("pieces=1"));
    REQUIRE(warn.contains("status=stopped"));
    REQUIRE(warn.contains(std::string{turn_trace()}));
    REQUIRE(logs.line_containing(spdlog::level::err, "brain: llm failed").empty());
    REQUIRE(any_line_containing(logs, "An unfinished second").empty());
}

/* Shutdown is the one thing that ends a delivery between two pieces: the pause throws, the piece that waited is not
   sent, the turn ends as the runner's normal shutdown path, and what went out stays. */
TEST_CASE("brain: a stream shutdown cancels sends nothing more", "[brain][live][RULE-CONTENT-09]") {
    Rig r;
    r.llm->deltas = texts({kFirst, kSecond, "Tail."});
    const auto delay = std::make_shared<LongAfterTheFirstDelay>();
    Run run(r.handler(SuspendingSleep{}, delay), inbound(5, "hello"));
    REQUIRE(btesting::wait_until([&] { return r.llm->written == 1; }));
    r.llm->released = 1;
    REQUIRE(btesting::wait_until([&] { return r.cap->sent() == 1; }));
    r.llm->released = 2;
    /* The second piece is confirmed: its typing indicator is out and the turn sits in the sixty-second pause. */
    REQUIRE(btesting::wait_until([&] { return delay->picks.load() == 2; }));
    REQUIRE(r.cap->typed() == 2);
    run.cancel.cancel();
    run.finish_cancelled();
    r.bus->drain().wait();

    REQUIRE(r.cap->texts() == texts({kFirstPiece}));
    REQUIRE(r.cap->typed() == 2);
    REQUIRE(r.llm->mood_calls == 0);
    REQUIRE(r.telemetry->chunks.at(0) == 1);
    REQUIRE(r.telemetry->chunks.at(2) == 1);
    REQUIRE(r.telemetry->chunks.at(1) == 0);
}

/* `brain.live_reply` off is the reply as it was: generated whole, one message, one typing indicator, one pause, and
   the delivery's counters untouched. */
TEST_CASE("brain: with the live reply off the reply is generated whole and sent once",
          "[brain][live][RULE-CONTENT-09]") {
    Rig r;
    r.llm->buffered = std::string{kWhole};
    Run run(r.handler(r.sleep, fixed(std::chrono::milliseconds{1500}), /*live=*/false), inbound(5, "hello"));
    run.finish();
    r.bus->drain().wait();

    REQUIRE(r.cap->texts() == texts({kWhole}));
    REQUIRE(r.cap->typed() == 1);
    REQUIRE(asked_count(r.sleep) == 1);
    REQUIRE(r.llm->streams == 0);
    REQUIRE(r.llm->generates == 1);
    for (const auto& count : r.telemetry->chunks)
        REQUIRE(count.load() == 0);
}

/* The two turns that are asked whole — one with a tool the model may call, one with nothing to answer, whose
   duplicate gate reads the entire reply — are still cut at the sentence ends and sent one piece at a time. */
TEST_CASE("brain: a turn with a tool to call, or nothing to answer, is asked whole and cut the same way",
          "[brain][live][RULE-CONTENT-09]") {
    Rig tooled;
    tooled.llm->buffered = kWhole;
    Run turn(tooled.handler(tooled.sleep, fixed(std::chrono::milliseconds{1500}), /*live=*/true,
                            std::make_shared<TooledExecutor>()),
             inbound(5, "hello"));
    turn.finish();
    tooled.bus->drain().wait();
    REQUIRE(tooled.llm->streams == 0);
    REQUIRE(tooled.llm->generates == 1);
    REQUIRE(tooled.cap->texts() == texts({kFirstPiece, kSecondPiece, "Tail."}));
    REQUIRE(tooled.cap->typed() == 3);
    REQUIRE(asked_count(tooled.sleep) == 3);
    REQUIRE(tooled.telemetry->chunks.at(0) == 3);

    Rig first;
    first.llm->buffered = kWhole;
    Run opening(first.handler(first.sleep, fixed(std::chrono::milliseconds{1500})), proactive());
    opening.finish();
    first.bus->drain().wait();
    REQUIRE(first.llm->streams == 0);
    REQUIRE(first.cap->texts() == texts({kFirstPiece, kSecondPiece, "Tail."}));
    REQUIRE(first.telemetry->proactive == 1); /* one unrequested message per turn, not per piece */
    std::scoped_lock lock(first.cap->mu);
    for (const auto& message : first.cap->msgs)
        REQUIRE_FALSE(message.message.reply_to_message_id.has_value());
}

/* An incoming media marker is the prompt's notation for what he sent, not an attachment command: the reply loses it,
   and the turn says so once, in a line that names the trace and chat and nothing of the words. */
TEST_CASE("E2E-LIVE-04 — A copied incoming attachment marker is not sent as a text reply",
          "[brain][live][RULE-CONTENT-09][e2e][E2E-LIVE-04]") {
    btesting::LogCapture logs;
    Rig whole;
    whole.llm->buffered = std::string{kFirst} + "[photo]";
    Run whole_run(whole.handler(whole.sleep, fixed(std::chrono::milliseconds{1500}), /*live=*/true,
                                std::make_shared<TooledExecutor>()),
                  inbound(5, "hello"));
    whole_run.finish();
    whole.bus->drain().wait();
    REQUIRE(whole.llm->streams == 0);
    REQUIRE(whole.llm->generates == 1);
    REQUIRE(whole.cap->texts() == texts({kFirstPiece}));
    REQUIRE(whole.telemetry->chunks.at(0) == 1);

    const auto warning = any_line_containing(logs, "brain: reply attachment marker stripped");
    REQUIRE(warning.contains("trace_id="));
    REQUIRE(warning.contains("chat_id=77"));
}

/* The same rule over the other two delivery paths: a streamed reply and one with brain.live_reply off. */
TEST_CASE("brain: an incoming attachment marker is stripped from a streamed or a whole-reply run", "[brain][live]") {
    btesting::LogCapture logs;
    const auto marker_reply = std::string{kFirst} + "[photo]";

    Rig streamed;
    streamed.llm->deltas = texts({std::string{kFirst}, "[photo]"});
    streamed.llm->released = 100;
    Run stream_run(streamed.handler(streamed.sleep, fixed(std::chrono::milliseconds{1500})), inbound(5, "hello"));
    stream_run.finish();
    streamed.bus->drain().wait();
    REQUIRE(streamed.llm->streams == 1);
    REQUIRE(streamed.cap->texts() == texts({kFirstPiece}));
    REQUIRE(streamed.telemetry->chunks.at(0) == 1);

    Rig quiet;
    quiet.llm->buffered = marker_reply;
    Run quiet_run(quiet.handler(quiet.sleep, fixed(std::chrono::milliseconds{1500}), /*live=*/false),
                  inbound(5, "hello"));
    quiet_run.finish();
    quiet.bus->drain().wait();
    REQUIRE(quiet.llm->streams == 0);
    REQUIRE(quiet.llm->generates == 1);
    REQUIRE(quiet.cap->texts() == texts({kFirstPiece}));
    REQUIRE(quiet.telemetry->chunks.at(0) == 0);

    REQUIRE_FALSE(any_line_containing(logs, "brain: reply attachment marker stripped").empty());
}
