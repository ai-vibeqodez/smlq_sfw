/** @file turn_pipeline.hpp TurnInput, TurnPipeline — one turn's stages, from the burst to the reply, its pieces and
    its two bounded tails */

#ifndef BRAIN_TURN_PIPELINE_HPP
#define BRAIN_TURN_PIPELINE_HPP

/* The reply's stages live here, not in its handler: an inbound burst today and a proactive or deferred turn from the
   later tasks run the same code, and a phase that adds a stage (tools, hearing, seeing, live replies) adds it once.
   A seam only Brain consumes, so it lives in the domain's public include and never in `core`. */

#include "brain/activity.hpp"
#include "brain/attitude.hpp"
#include "brain/echo_delay.hpp"
#include "brain/handler.hpp"
#include "brain/mood.hpp"
#include "brain/personality.hpp"
#include "brain/prompt_builder.hpp"
#include "brain/proactive.hpp"
#include "brain/prompt_source.hpp"
#include "character/reply_style.hpp"
#include "core/channel/management.hpp"
#include "core/channel/message.hpp"
#include "core/channel/queries.hpp"
#include "core/config/facts.hpp"
#include "core/config/llm.hpp"
#include "core/config/presence.hpp"
#include "core/events/turn.hpp"
#include "core/llm/illm_client.hpp"
#include "core/media/imedia.hpp"
#include "core/storage/deferred_turn_store.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/tools/executor.hpp"
#include "core/trace/turn_trace.hpp"
#include "core/types.hpp"
#include "tools/tool_index.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tobus/event_bus.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

/* One turn as the pipeline receives it: the burst in the order it was said, the last message being what the reply
   answers and the earlier ones its context. `sequence` is the turn's ordering id within the chat — an inbound
   burst's is its last message id — and `trigger` is what asked for it (core/events/turn.hpp); `trace_id` is the trace
   every stage and command carries. */
struct TurnInput {
    core::TraceId trace_id;
    core::ChatId chat_id{};
    core::MessageId sequence{};
    core::events::TurnTrigger trigger = core::events::TurnTrigger::inbound;
    std::vector<core::channel::IncomingMessage> current;
};

/* One turn's stages: the note's transcript when the burst's last message is a voice note, the image's description
   when it is a photo, a sticker or a video note, the typing indicator, the presence pause once for the turn, the
   newest stored window, the query embedding and the chat's similar older messages, the web chunks that same embedding
   retrieves (the newest documents when it retrieved none), the facts at or above `facts.min_confidence`, the approved
   profile and the chat's mood, the bounded prompt, the bounded tool loop
   (`brain::ToolRunner`: one generation, or one per round while the model asks for work), the reply rendered by the
   injected `ReplyStyle` in the order the channel sends and the history keeps it, the publish, and the bounded side
   calls that follow the reply — the fact extraction, the mood proposal, and, for a contact's chat only, the standing
   proposal `assess_contact`. The prompt always states who is speaking, in one fixed line after the persona: the
   husband's chat says so, and a contact's carries the label the attitude engine read once for this reply. A reply whose
   generation fails after its retries still answers — the fixed fallback, never silence. Every collaborator is
   injected, and the same stages serve every trigger.

   With `brain.live_reply` on (the default) the reply arrives as a person sends it: a turn with no tool to call is
   read as it is written, its text is cut where a sentence or a paragraph ends, and each piece goes out as its own
   message after a typing indicator and the presence pause — never an edit, and a piece already sent is never
   retracted. The pause before a piece after the first is the delay policy's draw moved up so that it is never
    shorter than one refill period of the chat's `sendMessage` quota (`telegram.message_rate`, handed in through
    `create_orchestrator`) plus 250 ms: every piece spends one token of that bucket, a piece offered before the bucket
    gave one back is refused and dropped, and the spread of the draws above the policy's minimum is kept. A stream
    that fails before its first piece answers with the fallback; one that fails later stops on
   what went out. The reply of any other turn — a tool round, a turn with nothing to answer, a client that cannot
   stream — arrives whole and is cut the same way before it is sent. Off, every reply is one message.

   A proactive turn is the same stages with nothing to answer: the prompt's last message is an instruction to write
   first rather than a burst, there is no reply-to, and the four gates that only an unrequested message needs apply —
   the chat is not `chatting` (so the word is not the reply path's, `activity`), no fallback (a message saying
   she cannot answer answers nothing), no repeat of her own last message, and both tails skipped, because both read his
   words and he said nothing. Each of those is one suppression the pipeline records with its trace, and none is
   retried: a missed proactive message is not a backlog. */
/* What the reply's stage answers: whether a reply reached the bus, and the model's reply it published — empty when
   none did, because a failed generation, a failed stream, a suppressed proactive turn and a shutdown publish nothing
   for the tails to read. */
struct SentReply {
    bool answered = false;
    std::string published;
    /* A destructive or privileged tool stopped at the checkpoint: the reply is the confirmation ask, not a model
       reply, and the pending row waits for the owner's explicit answer. */
    bool confirmation_pending = false;
    std::string confirmation_tool;
};

/* What one turn left behind: whether a reply reached the bus and whether its checkpoint is waiting for the owner's
   explicit confirmation. The state is this value and the `confirm_interrupt` journal step, never the reply's text. */
struct TurnOutcome {
    bool answered = false;
    bool confirmation_pending = false;
    std::string confirmation_tool;
};

/* What the checkpoint read from the owner's one message: whether the fixed confirmation lets the next tool call resume
   the pending row, or the cancellation outcome that ends the turn. */
struct CheckpointAnswer {
    bool owner_confirmed = false;
    std::optional<TurnOutcome> ended;
};

/* The owner's explicit confirmation and cancellation in chat. The words are fixed so the pipeline never guesses from
   prose: the model re-proposes the pending call after the first, and the second removes the pending row without
   running anything. */
inline constexpr std::string_view kOwnerConfirmation = "подтверждаю";
inline constexpr std::string_view kOwnerCancellation = "отмена";

class TurnPipeline final {
public:
    TurnPipeline(std::shared_ptr<aw::tobus::IEventBus> bus, std::shared_ptr<core::ITelemetry> telemetry,
                 std::shared_ptr<core::llm::ILLMClient> llm, std::shared_ptr<core::IMemoryStore> memory,
                 std::shared_ptr<IPromptBuilder> prompt, std::shared_ptr<IPersonalityEngine> personality,
                 std::shared_ptr<IMoodEngine> mood, std::shared_ptr<IAttitudeEngine> attitude,
                 std::shared_ptr<IActivityEngine> activity, std::shared_ptr<IPromptSource> prompt_source,
                 ReplyStyle style, std::shared_ptr<EchoDelayPolicy> delay_policy, sleep_fn sleep,
                 core::FactsConfig facts, core::UserId husband_user_id, steady_clock_fn clock, wall_clock_fn wall,
                 std::shared_ptr<core::IDeferredTurnStore> deferred = {}, core::PresenceConfig presence = {},
                 next_quiet_end_fn next_quiet_end = {}, std::shared_ptr<core::IToolExecutor> tools = {},
                 core::LlmToolsConfig tools_config = {},
                 std::shared_ptr<core::channel::IChannelQueries> channel_queries = {},
                 std::shared_ptr<core::media::ITranscriber> transcriber = {},
                 std::shared_ptr<core::media::IImageDescriber> describer = {}, bool live_reply = true,
                 std::shared_ptr<ToolIndex> tool_index = {}, nonce_fn nonce = {}, bool rerank_enabled = false,
                 std::shared_ptr<core::IConfirmationCheckpoint> confirmations = {},
                 std::shared_ptr<core::ITurnTraceWriter> trace_writer = {},
                 std::chrono::milliseconds chat_quota_refill = {})
        : sleep_(std::move(sleep)),
          clock_(std::move(clock)),
          wall_(std::move(wall)),
          next_quiet_end_(std::move(next_quiet_end)),
          nonce_(std::move(nonce)),
          style_(std::move(style)),
          husband_user_id_(husband_user_id),
          bus_(std::move(bus)),
          telemetry_(std::move(telemetry)),
          llm_(std::move(llm)),
          memory_(std::move(memory)),
          prompt_(std::move(prompt)),
          personality_(std::move(personality)),
          mood_(std::move(mood)),
          attitude_(std::move(attitude)),
          activity_(std::move(activity)),
          prompt_source_(std::move(prompt_source)),
          delay_policy_(std::move(delay_policy)),
          chat_quota_refill_(chat_quota_refill),
          facts_(facts),
          deferred_(std::move(deferred)),
          tools_(std::move(tools)),
          queries_(std::move(channel_queries)),
          transcriber_(std::move(transcriber)),
          describer_(std::move(describer)),
          tool_index_(std::move(tool_index)),
          tools_config_(tools_config),
          presence_(presence),
          live_reply_(live_reply),
          rerank_enabled_(rerank_enabled),
          confirmations_(std::move(confirmations)),
          trace_(std::move(trace_writer)) {}

    /* The turn, run to completion: everything the input needs is read here, the reply goes to the bus, and the two
       tails follow it on the same lane. A turn that shutdown cancelled before its publish sends and records nothing;
       a proactive turn records its own suppression when one of its gates stopped it. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<TurnOutcome> run(TurnInput input,
                                                                   aw::tpl::threading::CancellationToken cancel);

    /* What the husband reads when the model could not be reached. */
    static constexpr std::string_view kFallbackReply = "Извини, сейчас не могу ответить. Попробуй чуть позже.";

    /* What he reads when the note could not be turned into words, or the image could not be described — Telegram
       would not give the bytes, or the speech service or the vision projector did not answer: one short sentence that
       asks him to say it again, never silence and never a retry. */
    static constexpr std::string_view kMediaFallbackReply = "не расслышала, повтори?";

    /* How many cosine candidates the reranker may reorder before the final `core::kSearchHits` are read with their
       dialogue windows; the cross-encoder changes the choice, not the prompt's budget. */
    static constexpr std::size_t kRerankCandidates = 16;

    /* What the pause behind a later piece adds to one refill period of the chat's `sendMessage` quota before it is
     * taken as the floor: the bucket refills in floating point and no sleeper is exact, and a pause of exactly one
     * period would now and then find 0.999 of a token. */
    static constexpr std::chrono::milliseconds kChatQuotaMargin{250};

private:
    [[nodiscard]] std::chrono::steady_clock::time_point now() const { return clock_(); }

    /* The checkpoint's own read of the owner's answer: the fixed confirmation resumes the pending row and the fixed
       cancellation removes it, publishing the one notice a cancellation gets. Answers an outcome when cancellation
       ended the turn, and sets `owner_confirmed` when the next tool call may resume the pending operation. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<CheckpointAnswer>
    checkpoint_answer(std::string_view text, core::UserId sender_user_id, core::TraceId trace, core::ChatId chat_id,
                      core::MessageId message_id);

    /* One record per suppressed proactive occurrence: the reason and the trace, counted once and never the text. A
       suppression is final for that occurrence, so nothing here is retried. */
    void suppress(core::TraceId trace, core::ChatId chat_id, core::MessageId sequence,
                  core::ProactiveSuppression reason) const;

    /* The sleep gate: stores one row per message of the burst, due at the next quiet-window end, and answers whether
       the turn is now the queue's. False means the caller answers now — the queue took nothing, or took some rows and
       gave them back. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<bool> defer_until_wake(core::TraceId trace, TurnInput input);

    /* The one reply a media message that could not be turned into words gets — a note that could not be heard, an
       image that could not be described: the fixed sentence, rendered like every reply, published as the whole turn.
       Nothing is retried, and nothing is published once shutdown began. */
    void answer_media_fallback(core::TraceId trace, core::ChatId chat_id, core::MessageId message_id,
                               const aw::tpl::threading::CancellationToken& cancel,
                               std::chrono::steady_clock::time_point started) const;

    /* The store's copy of a media message's words — a transcript or a description — published before the prompt is
       built, so the writer attaches it to the row and embeds it for a later recall while this turn waits for neither.
       The event carries everything the row needs, because it may reach the writer before the message itself does. */
    void publish_media_text(core::TraceId trace, const core::channel::IncomingMessage& message, core::MessageKind kind,
                            std::string_view text) const;

    /* The note's words: the channel's bytes, then the transcriber's text. Two failures, one answer to him — nothing
       here retries, and neither the bytes nor the text is ever logged. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::optional<std::string>>
    transcribe_note(core::TraceId trace, core::channel::Attachment attachment, core::ChatId chat_id,
                    core::MessageId message_id, aw::tpl::threading::CancellationToken cancel);

    /* The image's words: the channel's bytes, then the describer's text. Two failures, nothing to him but the fixed
        sentence the caller answers with — nothing here retries, and neither the bytes nor the text is ever logged. The
        mime is read here from the bytes, because the attachment carries none and the kind cannot always name one. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::optional<std::string>>
    describe_image(core::TraceId trace, core::channel::Attachment attachment, core::ChatId chat_id,
                   core::MessageId message_id, aw::tpl::threading::CancellationToken cancel);

    /* Expands the search's hits into dialogue frames with their two neighbouring turns each, at most
       `core::kSearchHits` reads, and merges the same-chat overlaps. A failed read keeps the bare hit and logs one
       Warn; a hit retention removed between the search and this read contributes no frame. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::vector<PromptExcerpt>>
    expand_recall(core::TraceId trace, core::ChatId chat_id, std::vector<core::SearchHit> hits);

    /* Reorders the top `kRerankCandidates` the cosine search returned by the reranker's score, ties by cosine then
       message id. An empty endpoint, a failed call or fewer than two candidates leaves the cosine order and records
       its outcome; no query, candidate or score reaches a log. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::vector<core::SearchHit>>
    rerank_recall(core::TraceId trace, core::ChatId chat_id, std::string_view query, std::vector<core::SearchHit> hits);

    /* The text the semantic search embeds: the last few turns of the burst and the stored window, deduplicated by
       message id and joined chronologically. */
    [[nodiscard]] static std::string recall_query_text(const std::vector<core::MemoryMessage>& history,
                                                       const std::vector<core::channel::IncomingMessage>& current);

    /* A short follow-up's standalone query: one bounded generate on the reply client, accepted as trimmed text under
       its bounds or falling back to the raw query. Counts ok, fallback or skipped; cancellation propagates before the
       embedding. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::optional<std::string>>
    rewrite_recall_query(core::TraceId trace, core::ChatId chat_id, std::string_view query, bool has_burst,
                         std::string_view last_message, std::string_view persona,
                         aw::tpl::threading::CancellationToken cancel);

    /* The reply's own tail: one bounded generate over `burst` with the facts schema, then one upsert per accepted
       fact. A failed or refused answer is one Warn and one counter, and the reply is already published. */
    /* The reply's own stage, after the prompt: the tool loop — read as it is written when the turn may — the pieces
       cut where a sentence or a paragraph ends and published one by one, the fallback, the proactive duplicate gate,
       the processing observation. What it answers says whether a reply reached the bus, which is what the tails
       follow, and — when one did — the model's reply the pieces were cut from: the contact's proposal reads the
       exchange, and what was published is what it judges. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<SentReply>
    send_reply(TurnInput input, core::MessageId message_id, core::UserId sender_user_id,
               std::vector<core::llm::ChatMessage> messages, std::string last_reply, bool owner_confirmed,
               aw::tpl::threading::CancellationToken cancel, std::chrono::steady_clock::time_point started);

    /* The pieces onto the bus, each rendered on its own: `model` is the command every piece is a copy of — the
       trace, the chat and the reply-to — and `sent` is how many the turn already published. Before every piece after
       the turn's first, one typing indicator and the pause `piece_pause` answers. The answer is how many
       of them were published: fewer than were handed over means shutdown ended it, and the piece that waited was not
       sent. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<std::size_t>
    send_pieces(core::TraceId trace, core::ChatId chat_id, core::channel::SendMessageCommand model,
                std::vector<std::string> pieces, std::size_t sent, aw::tpl::threading::CancellationToken cancel);

    /* The pause before a piece after the turn's first: the delay policy's draw, moved up so that it is never shorter
     * than one refill period of the chat's `sendMessage` quota plus `kChatQuotaMargin`. The whole range of the policy
     * moves by the distance between its own minimum and that floor, so a draw keeps its distance above the minimum.
     * No refill period, which is no quota handed in, leaves the draw the policy's own. */
    [[nodiscard]] std::chrono::milliseconds piece_pause() const;

    /* A delivery that shutdown ended, after `pieces` went out: one Debug line and one counter. Nothing is retracted
       and nothing more is sent. */
    void reply_cancelled(core::TraceId trace, core::ChatId chat_id, std::size_t pieces) const;

    [[nodiscard]] aw::tpl::threading::tasks::Task<void> extract_facts(core::TraceId trace, core::ChatId chat_id,
                                                                      core::MessageId message_id,
                                                                      std::string_view burst, std::string_view persona,
                                                                      aw::tpl::threading::CancellationToken cancel);

    /* The reply's second tail, after the facts: one bounded generate over the same burst with the mood schema, its
       answer parsed into a bounded signal and handed to the engine once. A failed, refused or cancelled answer is one
       Warn and one `mood_updates_total{label=error}`; the state and the reply stay as they were. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> update_mood(core::TraceId trace, core::ChatId chat_id,
                                                                    std::string_view burst, std::string_view persona,
                                                                    aw::tpl::threading::CancellationToken cancel);

    /* The reply's third tail, after the mood and only for a contact's chat: one bounded generate over the exchange —
       his burst and the reply just published, each framed — its answer parsed into the standing deltas and handed to
       the engine once. A failed, refused or cancelled answer is one Warn and one `attitude_proposals_total`; the
       standing and the reply stay as they were. The husband's chat and a turn with no sender never reach it. */
    [[nodiscard]] aw::tpl::threading::tasks::Task<void> assess_contact(core::TraceId trace, core::ChatId chat_id,
                                                                       std::string_view burst, std::string_view reply,
                                                                       std::string_view nonce, std::string_view persona,
                                                                       aw::tpl::threading::CancellationToken cancel);

    /* Fields are ordered by alignment, not by topic, to keep the object's padding small. */
    sleep_fn sleep_;
    steady_clock_fn clock_;
    /* The wall clock the activity gate measures his newest message against: a message's own timestamp is the store's,
       so only a wall clock can say how long ago it was. */
    wall_clock_fn wall_;
    /* When the night ends, from the shared window and the host's calendar: the due time of everything stored tonight. */
    next_quiet_end_fn next_quiet_end_;
    /* The turn's fence nonce, one draw per turn and handed to the builder with the request (`PromptRequest::nonce`).
       Absent leaves the nonce empty, which is what a rig that never frames a block gets. */
    /* ponytail: an absent nonce source frames with no nonce — a required parameter, a fixed source in every rig */
    nonce_fn nonce_;
    ReplyStyle style_;
    /* 0 is the documented unset value and matches no sender, so nobody's facts are extracted. */
    core::UserId husband_user_id_{};
    std::shared_ptr<aw::tobus::IEventBus> bus_;
    std::shared_ptr<core::ITelemetry> telemetry_;
    std::shared_ptr<core::llm::ILLMClient> llm_;
    std::shared_ptr<core::IMemoryStore> memory_;
    std::shared_ptr<IPromptBuilder> prompt_;
    std::shared_ptr<IPersonalityEngine> personality_;
    /* What the second tail's proposal is handed to: the engine clamps it and owns the row. */
    std::shared_ptr<IMoodEngine> mood_;
    /* The contact's standing: the prompt's one read per reply and the third tail's proposal. Never the husband's chat,
       which has no row and no proposal at all. */
    std::shared_ptr<IAttitudeEngine> attitude_;
    /* The one answer to "can she answer now": a proactive turn whose chat is `chatting` is the reply path's, and the
       window it reads is `presence.chatting_window_min` rather than a constant of this file. */
    std::shared_ptr<IActivityEngine> activity_;
    /* Read on every generation: the persona the config supplies, which a reload replaces in place. */
    std::shared_ptr<IPromptSource> prompt_source_;
    std::shared_ptr<EchoDelayPolicy> delay_policy_;
    /* One refill period of the chat's `sendMessage` quota (`telegram.message_rate`): the floor `piece_pause` moves a
     * later piece's pause up to. Zero means no quota was handed in, which is what a rig with no limiter gets. */
    std::chrono::milliseconds chat_quota_refill_{};
    core::FactsConfig facts_;
    /* The sleep gate's queue and its two settings; absent means the gate is off, which is what a rig that is not about
       deferral gets. */
    std::shared_ptr<core::IDeferredTurnStore> deferred_;
    /* The one path a tool call takes, injected as `core`'s query so this domain links no executor and no provider:
       absent means the turn has no tools to call, which is what a rig that is not about them gets. */
    std::shared_ptr<core::IToolExecutor> tools_;
    /* The channel's read side and the speech client, for the one stage that turns a note into words: absent means this
       build hears nothing, which is a channel that dropped the note and a rig that is not about hearing. */
    std::shared_ptr<core::channel::IChannelQueries> queries_;
    std::shared_ptr<core::media::ITranscriber> transcriber_;
    /* The image describer, for the stage that turns his photo, sticker or video-note thumbnail into words. Absent
       means this build sees nothing, which is a channel that dropped the image and a rig that is not about seeing — the
       filter admits an image only with vision on (RULE-CHAT-14), and the composition root builds the describer under
       the same restart-only switch. */
    std::shared_ptr<core::media::IImageDescriber> describer_;
    /* The catalog's retrieval index, built by the composition root and shared by every turn: a lookup pays the
       index's one embedding build, and the turns after it reuse it until the catalog version changes. Absent means a
       lookup falls back to the whole catalog. */
    std::shared_ptr<ToolIndex> tool_index_;
    /* The loop's one tunable — `llm.tools.max_rounds` — while its other bounds are `ToolRunner`'s own constants. */
    core::LlmToolsConfig tools_config_;
    core::PresenceConfig presence_;
    /* `brain.live_reply`: whether a reply is read as it is written and sent as consecutive messages. Read per turn
       off a pipeline built once, so an edit of the key is restart-only. */
    bool live_reply_ = true;
    /* Whether `llm.rerank_endpoint` is configured: off means no call and the `disabled` series, not an attempted
       request. Read per turn off a pipeline built once, so the setting is restart-only. */
    bool rerank_enabled_ = false;
    /* The checkpoint's narrow view of the channel: whether this owner has a pending confirmation in this chat and the
       cancellation that removes it. Absent for a rig or a channel with no management half. */
    std::shared_ptr<core::IConfirmationCheckpoint> confirmations_;
    /* The turn's journal: `confirm_interrupt` is recorded here, beside the ToolRunner's `tool_exec` steps. */
    std::shared_ptr<core::ITurnTraceWriter> trace_;
};

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_TURN_PIPELINE_HPP
