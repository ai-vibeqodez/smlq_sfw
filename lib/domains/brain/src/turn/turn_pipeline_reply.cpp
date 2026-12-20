/** @file turn_pipeline_reply.cpp The reply's stage: the tool loop — read as it is written when the turn may — the
    pieces cut where a sentence or a paragraph ends and published one by one behind a typing indicator and a pause,
    the fallback of a stream that failed before its first piece, and the stop after it */

#include "brain/turn_pipeline.hpp"

#include "tools/tool_runner.hpp"
#include "turn/reply_chunks.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/tasks/async_sleep.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {

namespace {

/* How often a turn reads what the stream confirmed while its reply is still being written: one wake a period for
   the whole process, because one lane serves every turn, and a finished sentence waits at most one period. */
/* ponytail: the delivery loop polls the chunker every 10 ms — a wake-up from the stream's thread if that ever shows */
constexpr std::chrono::milliseconds kPiecePoll{10};

} // namespace

/* One reply, from the tool loop to the bus. The turn's one typing indicator and presence pause are already behind
   it; what is published here is the reply and nothing twice: the pieces of a stream as its sentences end, or the
   whole reply cut in one go, or — with `brain.live_reply` off — the one message it always was. */
aw::tpl::threading::tasks::Task<SentReply>
TurnPipeline::send_reply(TurnInput input, core::MessageId message_id, core::UserId sender_user_id,
                         std::vector<core::llm::ChatMessage> messages, std::string last_reply, bool owner_confirmed,
                         aw::tpl::threading::CancellationToken cancel, std::chrono::steady_clock::time_point started) {
    const auto trace = input.trace_id;
    const auto chat_id = input.chat_id;
    const bool proactive = input.trigger == core::events::TurnTrigger::proactive;

    /* The loop's bounds and its per-generation reporting are `ToolRunner`'s; what stays here is what a turn does
       with the answer. */
    ToolRunner runner{llm_, tools_, tool_index_, telemetry_, tools_config_.max_rounds, clock_, trace_};
    /* Whether this turn may be read as it is written: the setting, and a turn that answers something. The runner
     * streams it only when it has no tool to call. A proactive turn is asked whole, because its duplicate gate reads
     * the entire reply before the first piece may go out. */
    const bool live = live_reply_ && !proactive;
    /* The one place the stream's thread and this coroutine meet: the deltas go in there, the pieces come out here. */
    auto chunks = std::make_shared<ReplyChunker>();
    core::llm::delta_fn on_delta;
    if (live) {
        const auto stream_started = now();
        /* Called on the model client's thread while this coroutine is elsewhere, so it holds what it uses by value:
         * a stream that shutdown abandons can outlive the pipeline that asked for it. */
        on_delta = [chunks, telemetry = telemetry_, clock = clock_, stream_started](std::string_view delta) {
            if (chunks->feed(delta)) telemetry->observe_llm_first_token(clock() - stream_started);
        };
    }
    /* What every piece is a copy of: the trace, the chat and — for a reply — the message it answers. A proactive
     * turn opens the conversation, so it has no reply-to. */
    core::channel::SendMessageCommand cmd;
    cmd.trace_id = trace;
    cmd.message.chat_id = chat_id;
    if (!proactive) cmd.message.reply_to_message_id = message_id;
    /* What already reached the bus when a stream fails or shutdown ends the turn: the count the log line names. */
    std::size_t pieces = 0;
    /* The prompt's incoming-provenance markers ('[photo]', '[voice note]' ...) are reserved for what he sent. A model
       that copies one into its reply is imitating an attachment, not sending one: strip it and say so once, so no
       marker ever leaves as a text message. */
    bool marker_stripped = false;
    const auto note_marker_stripped = [&] {
        if (marker_stripped) return;
        marker_stripped = true;
        tel::Warn("brain: reply attachment marker stripped trace_id={} chat_id={} — only a tool attaches a file", trace,
                  chat_id);
    };
    const auto clean_reply = [&](std::string_view text) {
        auto cleaned = without_provenance_markers(text);
        if (cleaned != text) note_marker_stripped();
        return cleaned;
    };
    const auto clean_pieces = [&](std::vector<std::string> parts) {
        std::vector<std::string> sendable;
        sendable.reserve(parts.size());
        for (auto& piece : parts) {
            auto cleaned = clean_reply(piece);
            if (!cleaned.empty()) sendable.push_back(std::move(cleaned));
        }
        return sendable;
    };

    /* Eager: the loop, and with it the stream, is running before it is awaited. */
    auto turn = runner.run(trace, chat_id, proactive ? core::MessageId{0} : message_id, sender_user_id,
                           std::move(messages), cancel, std::move(on_delta), owner_confirmed);
    if (live) {
        bool stopped = false;
        try {
            while (!stopped && !turn.await_ready()) {
                auto batch = clean_pieces(chunks->take());
                const auto count = batch.size();
                const auto sent = co_await send_pieces(trace, chat_id, cmd, std::move(batch), pieces, cancel);
                pieces += sent;
                stopped = sent < count;
                if (!stopped) co_await aw::tpl::threading::tasks::async_sleep(kPiecePoll, cancel);
            }
        } catch (const aw::tpl::OperationCanceledException&) {
            stopped = true;
        }
        if (stopped) {
            /* The stream ends before this frame goes, because it runs on the runner above: its token is the turn's,
             * so it ends at its next chunk. The cancellation then leaves the way a round's does — as the loop's own
             * exception, the runner's normal shutdown path. */
            co_await turn.completion();
            reply_cancelled(trace, chat_id, pieces);
            throw aw::tpl::OperationCanceledException{};
        }
    }
    std::expected<ToolRunOutcome, core::Error> result;
    try {
        result = co_await std::move(turn);
    } catch (const aw::tpl::OperationCanceledException&) {
        if (live) reply_cancelled(trace, chat_id, pieces);
        throw;
    }
    /* The generation may have returned just as stop() cancelled; never publish once shutdown began. The check and
       the publish are not atomic — a stop that lands between them still puts one command on the bus — which is the
       contract, not a gap a lock here could close: the composition root drains once more after stop() returned, so
       that command reaches a consumer that is still alive. */
    if (cancel.is_cancellation_requested()) {
        if (live) reply_cancelled(trace, chat_id, pieces);
        co_return SentReply{};
    }

    if (!result) {
        const auto& error = result.error();
        if (pieces > 0) {
            /* A stream that failed after its first piece: what went out was whole sentences and stays, and the tail
             * the model did not finish is dropped — never sent as a fragment, never replaced. No retraction, no edit,
             * no second attempt. */
            telemetry_->reply_stream_failure();
            tel::Warn("brain: reply stopped trace_id={} chat_id={} pieces={} status=stopped code={}: {} — nothing is "
                      "retracted and the unsent tail is not sent",
                      trace, chat_id, pieces, error.code_name(), error.message);
            co_return SentReply{};
        }
        tel::Error("brain: llm failed trace={} chat={} code={}: {}", trace, chat_id, error.code_name(), error.message);
        /* One attempt and no retry is the stream's own contract, so a failure here is never a retried one. */
        if (live) telemetry_->reply_stream_failure();
        /* Only a reply takes the fallback: an unrequested message that says she cannot answer answers nothing, so
         * the turn ends here and the suppression is what it leaves. */
        if (proactive) {
            suppress(trace, chat_id, input.sequence, core::ProactiveSuppression::resource);
            co_return SentReply{};
        }
        /* The fallback is one more thing a person would have typed, so it is rendered and sent like every reply. */
        cmd.message.text = style_.render(kFallbackReply);
        bus_->publish(cmd);
        if (live_reply_) {
            tel::Info("brain: reply delivered trace_id={} chat_id={} pieces=1 status=fallback", trace, chat_id);
            telemetry_->reply_chunk(core::ReplyStatus::fallback);
        }
        telemetry_->observe_processing(now() - started);
        co_return SentReply{};
    }

    /* The reply the model wrote is the reply that leaves: an incoming-media marker copied into it is stripped before
       the duplicate gate and both delivery paths, so a whole reply and a streamed piece obey the same rule. */
    result->reply = clean_reply(result->reply);

    /* The checkpoint interrupted a destructive or privileged call: ask the owner and publish nothing else. The state is
       this branch and the `confirm_interrupt` journal step, never the words the model wrote. The ask names the tool it
       saw and the fixed answer; no nonce, argument or target is in it. */
    if (result->confirmation_pending) {
        cmd.message.text =
            "Подтверди операцию «" + result->confirmation_tool + "». Ответь «" + std::string{kOwnerConfirmation} + "».";
        bus_->publish(cmd);
        tel::Info("brain: confirmation asked trace={} chat={} tool={}", trace, chat_id, result->confirmation_tool);
        co_return SentReply{.answered = true,
                            .published = {},
                            .confirmation_pending = true,
                            .confirmation_tool = result->confirmation_tool};
    }

    /* A proactive turn that would repeat her own last message is not written — saying the same thing twice unprompted
     * is the one thing a companion may not do. A reply always answers, so it has no such gate. The gate reads the
     * rendered whole, which is what the store kept and why that turn is asked whole. */
    if (proactive && style_.render(result->reply) == last_reply) {
        suppress(trace, chat_id, input.sequence, core::ProactiveSuppression::duplicate);
        co_return SentReply{};
    }
    if (!live_reply_) {
        /* The rendered reply, not the model's: this is the text Telegram echoes in MessageSentEvent, so the
         * conversation history stores what was actually said. A reply that was only an attachment marker leaves
         * nothing to send. */
        cmd.message.text = style_.render(result->reply);
        if (cmd.message.text.empty()) co_return SentReply{};
        bus_->publish(cmd);
        tel::Info("brain: llm reply trace={} chat={} reply_len={} prompt_tokens={} completion_tokens={} rounds={} "
                  "calls={}",
                  trace, chat_id, cmd.message.text.size(), result->prompt_tokens, result->completion_tokens,
                  result->rounds, result->calls);
    } else {
        /* What is still held is the last pieces: what the stream finished on, or — for a reply that arrived whole,
         * a tool round included — the whole of it, cut in one go by the same planner. A reply that cuts to nothing —
         * blank text the client did not refuse — goes out whole, as it always did. */
        if (!chunks->begun()) chunks->feed(result->reply);
        auto tail = chunks->rest();
        const bool no_tail = tail.empty();
        tail = clean_pieces(std::move(tail));
        if (tail.empty() && no_tail && !result->reply.empty()) tail.push_back(style_.render(result->reply));
        const auto count = tail.size();
        const auto sent = co_await send_pieces(trace, chat_id, cmd, std::move(tail), pieces, cancel);
        if (sent < count) {
            reply_cancelled(trace, chat_id, pieces + sent);
            co_return SentReply{};
        }
        pieces += sent;
        tel::Info("brain: reply delivered trace_id={} chat_id={} pieces={} status=ok", trace, chat_id, pieces);
    }
    /* An unrequested message that reached the bus is the one thing this direction produces, so it is recorded as
       such — the text never is. */
    if (proactive) {
        tel::Info("proactive: sent trace_id={} chat_id={} sequence={}", trace, chat_id, input.sequence);
        telemetry_->proactive_sent();
    }
    telemetry_->observe_processing(now() - started);
    /* What the pieces were cut from, for the contact's proposal: the exchange it judges is what went out. */
    co_return SentReply{
        .answered = true, .published = result->reply, .confirmation_pending = false, .confirmation_tool = {}};
}

aw::tpl::threading::tasks::Task<std::size_t> TurnPipeline::send_pieces(core::TraceId trace, core::ChatId chat_id,
                                                                       core::channel::SendMessageCommand model,
                                                                       std::vector<std::string> pieces,
                                                                       std::size_t sent,
                                                                       aw::tpl::threading::CancellationToken cancel) {
    std::size_t published = 0;
    try {
        for (auto& piece : pieces) {
            /* She is typing again before each message after the first: the indicator, then the pause the chat's
             * quota needs and the policy draws. The bus runs every delivery on the pool, so two commands published
             * back to back may be taken in either order: each command has reached the channel before the next one is
             * published. */
            if (sent > 0) {
                bus_->publish(core::channel::SendTypingCommand{trace, chat_id});
                co_await bus_->drain();
                co_await sleep_(piece_pause(), cancel);
            }
            if (cancel.is_cancellation_requested()) co_return published;
            /* Rendered per piece, typos included: a piece is the message, and what Telegram echoes is what the store
             * keeps. */
            model.message.text = style_.render(piece);
            bus_->publish(model);
            co_await bus_->drain();
            ++sent;
            ++published;
            telemetry_->reply_chunk(core::ReplyStatus::ok);
        }
        co_return published;
    } catch (const aw::tpl::OperationCanceledException&) {
        /* The pause is where shutdown finds a turn that is between two pieces; the piece that waited is not sent. */
        co_return published;
    }
}

std::chrono::milliseconds TurnPipeline::piece_pause() const {
    const auto drawn = delay_policy_->pick();
    if (chat_quota_refill_ <= std::chrono::milliseconds{}) return drawn;
    /* The distance the policy's whole range moves: its minimum lands on the floor, and a draw stays as far above it
     * as it was above its own minimum. A policy already at or above the floor moves not at all. */
    const auto quota_floor = chat_quota_refill_ + kChatQuotaMargin;
    return drawn + std::max(std::chrono::milliseconds{}, quota_floor - delay_policy_->minimum());
}

void TurnPipeline::reply_cancelled(core::TraceId trace, core::ChatId chat_id, std::size_t pieces) const {
    /* Counted once whatever had already gone out: the delivery is what shutdown ended, not the pieces. */
    tel::Debug("brain: reply cancelled trace_id={} chat_id={} pieces={} status=cancelled — nothing more is sent", trace,
               chat_id, pieces);
    telemetry_->reply_chunk(core::ReplyStatus::cancelled);
}

} // namespace aw::smlq_sfw::brain
