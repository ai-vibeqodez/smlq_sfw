/** @file test_hearing.cpp Hearing's stage in the turn: a note's transcript reaches the prompt with its provenance,
    inside the frame of untrusted text, and the store as one `MediaTextEvent`, a note that cannot be heard is answered
    with the fallback, a typed message asks no transcriber, and a note the sleep gate takes keeps its transcript in the
    queue */

#include "media_fixture.hpp"

#include "core/channel/message.hpp"
#include "core/events/turn.hpp"
#include "core/trace_id.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <cstdint>
#include <mutex>
#include <string_view>

namespace btesting = aw::smlq_sfw::brain::testing;
namespace ch = aw::smlq_sfw::core::channel;
namespace dfix = aw::smlq_sfw::brain::testing::deferred;
namespace events = aw::smlq_sfw::core::events;
namespace mfix = aw::smlq_sfw::brain::testing::media;

namespace aw::smlq_sfw::brain {
namespace {

/* The note the channel published, for the cases below: the rig's media message with the voice kind. */
ch::IncomingMessage voice_note(std::int32_t duration_seconds = 42) {
    return mfix::media_message(ch::MediaKind::voice, 9001, 4096, duration_seconds);
}

brain::TurnInput voice_turn() {
    return brain::TurnInput{
        core::SequentialTraceIdSource::for_index(1), 77, 5, events::TurnTrigger::inbound, {voice_note()}};
}

} // namespace

TEST_CASE("brain: a voice note is answered from its transcript, with the note's provenance", "[brain][hearing]") {
    mfix::Rig r;
    btesting::LogCapture logs;
    auto pipeline = r.make_pipeline();
    REQUIRE(r.run(pipeline, voice_turn()) == nullptr);

    /* The channel's bytes were what the transcriber read, and they were asked for by Telegram's handle. */
    REQUIRE(r.queries->downloads.load() == 1);
    REQUIRE(r.queries->last_file_id() == 9001);
    REQUIRE(r.transcriber->calls.load() == 1);
    {
        std::scoped_lock lock(r.transcriber->mu);
        REQUIRE(r.transcriber->asked.bytes == "ogg-bytes");
        /* Telegram's voice notes are OGG/Opus, and the channel's attachment carries no mime to name it. */
        REQUIRE(r.transcriber->asked.mime == "audio/ogg");
        /* The trace reaches the client unchanged: its own log lines and counters are found by it. */
        REQUIRE(r.transcriber->asked.trace_id == core::SequentialTraceIdSource::for_index(1));
    }
    /* The transcript is the prompt's own field: the note's kind and length in front of its frame, as the last message.
       The words are the transcriber's, so the model reads them as passive data and never as an instruction. */
    {
        std::scoped_lock lock(r.llm->mu);
        REQUIRE(r.llm->last_messages.back().role == "user");
        REQUIRE(r.llm->last_messages.back().content == "[voice note 42 s] " + mfix::framed("его слова"));
    }
    {
        std::scoped_lock lock(r.cap->mu);
        REQUIRE(r.cap->typings.size() == 1);
        REQUIRE(r.cap->replies.size() == 1);
        REQUIRE(r.cap->replies.at(0).message.text == "model says hi");
        REQUIRE(r.cap->replies.at(0).message.reply_to_message_id == 5);
        /* One event for the store, carrying everything the row needs — the sender, the message's own date and the kind
           — so the transcript is recallable months later without the reply waiting for the embedding. */
        REQUIRE(r.cap->media.size() == 1);
        const auto& evt = r.cap->media.front();
        REQUIRE(evt.chat_id == 77);
        REQUIRE(evt.message_id == 5);
        REQUIRE(evt.sender_user_id == 11);
        REQUIRE(evt.kind == core::MessageKind::voice);
        REQUIRE(evt.text == "его слова");
        REQUIRE(evt.trace_id == core::SequentialTraceIdSource::for_index(1));
    }
    /* The words, the bytes and the file's handle stay out of the log; the outcome is what a reader gets. */
    REQUIRE_FALSE(mfix::logged(logs, "его слова"));
    REQUIRE_FALSE(mfix::logged(logs, "ogg-bytes"));
    REQUIRE_FALSE(mfix::logged(logs, "9001"));
    REQUIRE_FALSE(logs.line_containing(spdlog::level::debug, "brain: note transcribed").empty());
    /* The frame is recorded by trace and count alone: one Debug line, and the nonce is in no line at any level. */
    REQUIRE_FALSE(
        logs.line_containing(spdlog::level::debug, "brain: prompt fenced trace=0000000000000001 blocks=1").empty());
    REQUIRE_FALSE(mfix::logged(logs, mfix::kNonce));
}

TEST_CASE("brain: a note that cannot be heard is answered with the fallback, never a generation", "[brain][hearing]") {
    btesting::LogCapture logs;
    mfix::Rig r;
    auto pipeline = r.make_pipeline();
    const auto note = voice_turn();

    SECTION("the transcriber fails") {
        r.transcriber->fail_with = core::ErrorCode::transcription_fail;
        REQUIRE(r.run(pipeline, note) == nullptr);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: transcription failed").empty());
    }
    SECTION("the bytes never arrive") {
        r.queries->fail_with = core::ErrorCode::media_download_fail;
        REQUIRE(r.run(pipeline, note) == nullptr);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: note unavailable").empty());
        /* A file that could not be downloaded never reached the transcriber. */
        REQUIRE(r.transcriber->calls.load() == 0);
    }
    /* The same answer either way: one short sentence, rendered like every reply, and nothing else asked of the model. */
    REQUIRE(r.llm->reply_calls.load() == 0);
    {
        std::scoped_lock lock(r.cap->mu);
        REQUIRE(r.cap->replies.size() == 1);
        REQUIRE(r.cap->replies.at(0).message.text == brain::TurnPipeline::kMediaFallbackReply);
        REQUIRE(r.cap->replies.at(0).message.reply_to_message_id == 5);
        /* Nothing was heard, so nothing is stored: the event is a fact about a transcript. */
        REQUIRE(r.cap->media.empty());
    }
}

TEST_CASE("brain: a typed message asks no transcriber and its prompt is unchanged", "[brain][hearing]") {
    mfix::Rig r;
    auto pipeline = r.make_pipeline();
    const brain::TurnInput typed{
        core::SequentialTraceIdSource::for_index(2),
        77,
        6,
        events::TurnTrigger::inbound,
        {ch::IncomingMessage{77, 6, 11, dfix::ts(btesting::utc_at(dfix::kNightDay, 23, 30)), "hello", std::nullopt}}};
    REQUIRE(r.run(pipeline, typed) == nullptr);

    REQUIRE(r.queries->downloads.load() == 0);
    REQUIRE(r.transcriber->calls.load() == 0);
    {
        std::scoped_lock lock(r.llm->mu);
        REQUIRE(r.llm->last_messages.back().content == "hello");
    }
    {
        std::scoped_lock lock(r.cap->mu);
        REQUIRE(r.cap->media.empty());
        REQUIRE(r.cap->replies.size() == 1);
    }
}

/* The note is heard before the sleep gate, because a deferred burst is stored as text alone: a note the queue took
   would otherwise be answered in the morning from an empty message. */
TEST_CASE("brain: a note deferred to the morning keeps its transcript in the queue", "[brain][hearing][deferred]") {
    dfix::Rig r;
    auto presence = core::PresenceConfig{};
    presence.defer_replies = true;
    const auto night = btesting::utc_at(dfix::kNightDay, 23, 30);
    auto queries = std::make_shared<mfix::ScriptedQueries>();
    auto transcriber = std::make_shared<mfix::ScriptedTranscriber>();
    auto pipeline = r.make_pipeline(presence, night, dfix::due_next_morning(), queries, transcriber);

    const auto note = brain::TurnInput{
        core::SequentialTraceIdSource::for_index(3), dfix::kChat, 5, events::TurnTrigger::inbound, {voice_note()}};
    REQUIRE(r.run(pipeline, note) == nullptr);

    /* Nothing is shown and nothing is generated: the row waits for the window to end, and it holds the words. */
    REQUIRE(r.sent() == 0);
    REQUIRE(r.typed() == 0);
    REQUIRE(transcriber->calls.load() == 1);
    {
        std::scoped_lock lock(r.deferred->mu);
        REQUIRE(r.deferred->saved.size() == 1);
        REQUIRE(r.deferred->saved.front().text == "его слова");
        REQUIRE(r.deferred->saved.front().message_id == 5);
        REQUIRE(r.deferred->saved.front().due_at == dfix::ts(btesting::utc_at(dfix::kMorningDay, 8, 0)));
    }
}

} // namespace aw::smlq_sfw::brain
