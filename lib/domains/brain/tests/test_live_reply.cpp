/** @file test_live_reply.cpp the reply read as it is written: the piece that leaves while the stream is still open,
    the forty-character gate, one typing indicator and one pause per later piece — the pause paced by the chat's
    `sendMessage` quota, the policy's spread kept, and the rate the factory is handed turned into that floor — one send
    per piece and no edit, the
    fallback before the first piece, the stop after it, the cancelled stream, the setting switched off, and the turns
    that are asked whole and cut the same way. The three E2E-LIVE cases run here in the e2e binary: the real pipeline
    over the scripted model, as the lane and memory cases do */

#include "live_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
using live::ScriptedRangeDelay;
using live::SuspendingSleep;
using live::texts;
using live::TooledExecutor;
using live::turn_trace;
using std::chrono::milliseconds;
using Pauses = std::vector<std::chrono::milliseconds>;

/* Five sentences over the forty characters: five pieces, so five `sendMessage` to one chat — the shape a paced
   delivery is read with. */
constexpr std::array<std::string_view, 5> kFivePieces{"The first sentence is long enough to leave while she writes.",
                                                      "The second sentence is long enough to leave the same way.",
                                                      "The third sentence is long enough to leave while she writes.",
                                                      "The fourth sentence is long enough to leave the same way.",
                                                      "The fifth sentence is the last one, however long it is."};

/* The five pieces as the model writes them: one sentence a delta, the blank after it confirming its end. */
std::vector<std::string> five_piece_deltas() {
    std::vector<std::string> deltas;
    deltas.reserve(kFivePieces.size());
    for (const auto piece : kFivePieces)
        deltas.push_back(std::string{piece} + " ");
    return deltas;
}

/* One five-piece live reply over `delay`, with `refill` as one refill period of the chat's quota handed to the
   pipeline: the pauses the turn asked the sleeper for, in order. Five messages are on the bus when it answers. */
Pauses five_piece_pauses(std::shared_ptr<brain::EchoDelayPolicy> delay, milliseconds refill) {
    Rig r;
    r.llm->deltas = five_piece_deltas();
    r.llm->released = 100; /* the model writes the whole reply at once */
    Run run(r.handler(r.sleep, std::move(delay), /*live=*/true, {}, refill), inbound(5, "hello"));
    run.finish();
    r.bus->drain().wait();
    REQUIRE(r.cap->sent() == 5);
    std::scoped_lock lock(*r.sleep.mu);
    return *r.sleep.asked;
}

/* The same reply through the production factory, with `message_rate` the chat's quota handed to `create_orchestrator`
   the way the app hands it: the pipeline is built there, so the rate it was given is what becomes the floor behind a
   later piece. */
Pauses factory_pauses(std::shared_ptr<brain::EchoDelayPolicy> delay, std::optional<core::RateLimit> message_rate) {
    Rig r;
    r.llm->deltas = five_piece_deltas();
    r.llm->released = 100; /* the model writes the whole reply at once */
    brain::OrchestratorDeps deps;
    deps.echo_delay = std::move(delay);
    deps.sleep = r.sleep;
    deps.steady_clock = btesting::FakeClock{};
    deps.wall_clock = btesting::FixedWallClock{};
    core::FactsConfig facts;
    facts.enabled = false;
    core::BrainConfig style;
    style.typos_enabled = false;
    auto built = brain::create_orchestrator(r.bus, r.telemetry, r.llm, r.memory, nullptr, nullptr, r.prompt_source,
                                            core::UserId{}, facts, style, core::ProactiveConfig{},
                                            core::QuietHoursConfig{}, core::PresenceConfig{}, core::LlmToolsConfig{},
                                            {}, {}, {}, deps, /*rerank_enabled=*/false, {}, {}, message_rate);
    built.orchestrator->start();
    r.bus->publish(inbound(5, "hello"));
    /* The mood proposal is asked once the reply is out: the turn's own signal that the delivery is done. */
    REQUIRE(btesting::wait_until([&] { return r.cap->sent() == 5 && r.llm->mood_calls >= 1; }));
    built.orchestrator->stop();
    r.bus->drain().wait();
    std::scoped_lock lock(*r.sleep.mu);
    return *r.sleep.asked;
}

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
    /* The chat's `sendMessage` quota at its default refill of one token every 3 s, handed to the pipeline the way
       `create_orchestrator` hands it: a later piece's pause is the draw moved up to one refill period plus the 250 ms
       margin, so the piece finds the token the last one spent. */
    Run run(
        r.handler(r.sleep, fixed(std::chrono::milliseconds{1500}), /*live=*/true, {}, std::chrono::milliseconds{3000}),
        inbound(5, "hello"));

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
    REQUIRE(asked_at(r.sleep, 0) == std::chrono::milliseconds{1500}); /* the burst's own pause is the policy's draw */
    REQUIRE(asked_at(r.sleep, 1) == std::chrono::milliseconds{3250});
    REQUIRE(asked_at(r.sleep, 2) == std::chrono::milliseconds{3250});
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

/* Each piece of a live reply is one `sendMessage`, and the chat's bucket gives one token back per refill period of
   `telegram.message_rate`: a piece offered before that is refused and dropped, a sentence missing from the middle of
   what he reads. So the pause behind a later piece is the policy's draw moved up to one refill period plus the 250 ms
   margin (EVENT_FLOW § A reply sent while it is written; CONFIGURATION § Keys, under `brain.live_reply` and
   `telegram.message_rate`): 3,250 ms at the default quota of one token every 3 s. The
   burst's own pause is the draw, and a policy already at or above the floor is not moved. */
TEST_CASE("brain: a five-piece live reply is paced by the chat's sendMessage quota", "[brain][live]") {
    const milliseconds refill{3000};
    REQUIRE(five_piece_pauses(fixed(milliseconds{1500}), refill) ==
            Pauses{milliseconds{1500}, milliseconds{3250}, milliseconds{3250}, milliseconds{3250}, milliseconds{3250}});
    /* A fixed policy's own minimum is its one value: below the floor, it lands on it. */
    REQUIRE(five_piece_pauses(fixed(milliseconds{2000}), refill) ==
            Pauses{milliseconds{2000}, milliseconds{3250}, milliseconds{3250}, milliseconds{3250}, milliseconds{3250}});
    REQUIRE(five_piece_pauses(fixed(milliseconds{4000}), refill) ==
            Pauses{milliseconds{4000}, milliseconds{4000}, milliseconds{4000}, milliseconds{4000}, milliseconds{4000}});
    /* No quota handed in, which is a rig with no limiter: the policy's draws as they are. */
    REQUIRE(five_piece_pauses(fixed(milliseconds{1500}), milliseconds{}) ==
            Pauses{milliseconds{1500}, milliseconds{1500}, milliseconds{1500}, milliseconds{1500}, milliseconds{1500}});
}

/* The floor moves the policy's whole range, not every draw onto one wait: the shipped policy draws in 1,500–3,000 ms,
   and behind a later piece that range is 3,250–4,750 ms at the default quota, a draw staying as far above the floor
   as it was above its own minimum. The scripted policy names the arithmetic; the production one, whatever its engine
   draws, is held to the same two ranges. */
TEST_CASE("brain: the quota floor keeps the natural spread of the pauses", "[brain][live]") {
    const auto scripted = std::make_shared<ScriptedRangeDelay>();
    scripted->draws =
        Pauses{milliseconds{2000}, milliseconds{3000}, milliseconds{1500}, milliseconds{2500}, milliseconds{3000}};
    REQUIRE(five_piece_pauses(scripted, milliseconds{3000}) ==
            Pauses{milliseconds{2000}, milliseconds{4750}, milliseconds{3250}, milliseconds{4250}, milliseconds{4750}});

    const auto natural = five_piece_pauses(std::make_shared<brain::NaturalEchoDelay>(), milliseconds{3000});
    REQUIRE(natural.size() == 5);
    REQUIRE(natural.front() >= milliseconds{1500});
    REQUIRE(natural.front() <= milliseconds{3000});
    for (std::size_t at = 1; at < natural.size(); ++at) {
        REQUIRE(natural.at(at) >= milliseconds{3250});
        REQUIRE(natural.at(at) <= milliseconds{4750});
    }
}

/* The factory turns the rate it is handed into the floor, one refill period to the millisecond. A rate whose floor
   lies inside the policy's range moves the range by less than the default does: one token every 2 s is a 2,250 ms
   floor, so a 1,500 draw pauses 2,250 and a 3,000 draw 3,750. No rate at all leaves every draw the policy's own. (A
   rate that never refills is refused by the config validator, `refill_per_sec must be > 0`, so it cannot reach the
   factory from a configuration; the default quota is E2E-LIVE-05's, through the app's graph rig.) */
TEST_CASE("brain: create_orchestrator floors a later piece's pause by the quota it is handed", "[brain][live]") {
    const auto policy = [] {
        auto scripted = std::make_shared<ScriptedRangeDelay>();
        scripted->draws =
            Pauses{milliseconds{1500}, milliseconds{1500}, milliseconds{3000}, milliseconds{1500}, milliseconds{3000}};
        return scripted;
    };
    /* No quota: the draws as they are. */
    REQUIRE(factory_pauses(policy(), std::nullopt) ==
            Pauses{milliseconds{1500}, milliseconds{1500}, milliseconds{3000}, milliseconds{1500}, milliseconds{3000}});
    /* One token every 2 s: a 2,000 ms period, a 2,250 ms floor, the range moved up by 750 ms. */
    REQUIRE(factory_pauses(policy(), core::RateLimit{2.0, 0.5}) ==
            Pauses{milliseconds{1500}, milliseconds{2250}, milliseconds{3750}, milliseconds{2250}, milliseconds{3750}});
    /* To the millisecond, rounded: one token every 1/0.6 s is a 1,667 ms period, a 1,917 ms floor. */
    REQUIRE(factory_pauses(policy(), core::RateLimit{2.0, 0.6}) ==
            Pauses{milliseconds{1500}, milliseconds{1917}, milliseconds{3417}, milliseconds{1917}, milliseconds{3417}});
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
TEST_CASE("E2E-LIVE-04: A copied incoming attachment marker is not sent as a text reply",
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
