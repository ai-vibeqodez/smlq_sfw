/** @file turn_pipeline.cpp The turn's stages up to the reply and after it: one typing indicator and presence pause,
    the query embedding and semantic search, the web chunks the same embedding retrieves, the facts, the approved
    profile and the mood guidance the prompt carries,
    the bounded prompt — the burst being answered, or the instruction of a turn with nothing to answer — the reply's
    own stage (turn_pipeline_reply.cpp), and the bounded side calls that follow the published reply: the fact
    extraction, the mood proposal and, for a contact's chat, the standing proposal */

#include "brain/turn_pipeline.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <fmt/core.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::brain {
namespace {

/* Four letters or digits after trimming make a message worth embedding; `ok`, `lol`, `ага`, an emoji and a lone `+`
   carry too little to be about anything. */
constexpr std::size_t kMinInformationalLetters = 4;

/* Pairs of inclusive first/last code points: letters and decimal digits a message is typed in; punctuation, emoji
   and whitespace are outside every pair. */
constexpr std::array<char32_t, 34> kInformationalRanges{
    '0',    '9',    'A',    'Z',    'a',    'z',    0x00C0, 0x02AF, 0x0370, 0x037D, 0x037F, 0x052F,
    0x0531, 0x0588, 0x05D0, 0x05F2, 0x0620, 0x064A, 0x0660, 0x0669, 0x066E, 0x06FF, 0x0904, 0x097F,
    0x0E01, 0x0E5B, 0x3041, 0x30FA, 0x3400, 0x4DBF, 0x4E00, 0x9FFF, 0xAC00, 0xD7A3,
};

bool is_letter_or_digit(char32_t code_point) {
    for (std::size_t at = 0; at < kInformationalRanges.size(); at += 2) {
        if (code_point >= kInformationalRanges.at(at) && code_point <= kInformationalRanges.at(at + 1)) return true;
    }
    return false;
}
bool is_utf8_continuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}
/* The letters and digits in a UTF-8 message: a malformed byte counts as none. */
std::size_t informational_letters(std::string_view text) {
    std::size_t count = 0;
    for (std::size_t at = 0; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text.at(at));
        const auto ones = std::countl_one(lead);
        const std::size_t width = ones < 2 ? 1 : std::min<std::size_t>(static_cast<std::size_t>(ones), 4);
        if (width == 1) {
            if (is_letter_or_digit(static_cast<char32_t>(lead))) ++count;
            ++at;
            continue;
        }
        const auto mask = static_cast<char32_t>((1U << (7U - static_cast<unsigned>(width))) - 1U);
        auto code_point = static_cast<char32_t>(lead & mask);
        bool complete = at + width <= text.size();
        for (std::size_t offset = 1; complete && offset < width; ++offset) {
            if (!is_utf8_continuation(text.at(at + offset))) {
                complete = false;
                break;
            }
            const auto continuation = static_cast<unsigned char>(text.at(at + offset));
            code_point = static_cast<char32_t>((code_point << 6) | (continuation & 0x3F));
        }
        if (complete && is_letter_or_digit(code_point)) ++count;
        at += complete ? width : 1;
    }
    return count;
}

bool has_informational_content(std::string_view text) {
    return informational_letters(text) >= kMinInformationalLetters;
}

/* What both tails read: the burst in the order it was said, one message per line — the husband's own words, not the
   reply the model invented, and not a second read of the store. The burst's own bound (RULE-BRAIN-02/04) is what caps
   this: the runner holds at most 32 messages and hands a chat's batch over whole. */
std::string burst_text(const std::vector<core::channel::IncomingMessage>& current) {
    std::string text;
    for (const auto& message : current) {
        if (message.text.empty()) continue;
        if (!text.empty()) text += '\n';
        text += message.text;
    }
    return text;
}

/* What a proactive turn is told instead of a message to answer: one short message of her own, and none of the three
   things a model does when it is asked to open a conversation — explaining itself, apologising, or repeating what it
   already said. The persona supplies the voice, this supplies the occasion, and it is the prompt's last message. */
constexpr std::string_view kProactiveInstruction =
    "Сейчас он молчит. Напиши ему одно короткое сообщение от себя: мысль, вопрос или то, что вспомнилось из вашего "
    "разговора. Не объясняй, почему пишешь, не извиняйся и не повторяй то, что уже говорила.";

/* The burst's own message when it is a voice note, and nothing otherwise: the attachment is the one authority on how the
   message arrived, and the pointer is what the stage and the transcribe call need — the optional is checked once. */
const core::channel::Attachment* spoken_note(const std::vector<core::channel::IncomingMessage>& burst) {
    if (burst.empty() || !burst.back().attachment) return nullptr;
    const auto& attachment = burst.back().attachment.value();
    if (attachment.kind != core::channel::MediaKind::voice) return nullptr;
    return &attachment;
}

/* The burst's own message when it is an image — a photo, a sticker or a video note, asked for as its thumbnail — and
   nothing otherwise: the same one authority and the same single check as the note's. */
const core::channel::Attachment* seen_image(const std::vector<core::channel::IncomingMessage>& burst) {
    if (burst.empty() || !burst.back().attachment) return nullptr;
    const auto& attachment = burst.back().attachment.value();
    if (seen_message_kind(attachment.kind) == core::MessageKind::text) return nullptr;
    return &attachment;
}

/* The chat's last inbound message as the activity engine reads it: the newest stored message when he wrote it, and
   nothing when the chat's newest is her own reply — one bounded read, and only what it can actually say. */
[[nodiscard]] std::optional<core::Timestamp> last_inbound(const std::vector<core::MemoryMessage>& newest) {
    if (newest.empty() || newest.front().direction != core::MessageDirection::incoming) return std::nullopt;
    return newest.front().created_at;
}

} // namespace

/* One turn, one answer. The typing indicator and the presence pause happen once, then the newest stored window and
   the burst are turned into the bounded prompt, and the model is asked once for the last message. The earlier
   messages of the burst are context: the husband who sends three messages gets one reply. A proactive turn runs the
   same stages with no burst: the stored window and its instruction are the prompt, and the four gates below — the
   chat is not `chatting`, no fallback, no repeat, no tails — are what an unrequested message needs. */
aw::tpl::threading::tasks::Task<TurnOutcome> TurnPipeline::run(TurnInput input,
                                                               aw::tpl::threading::CancellationToken cancel) {
    /* A proactive turn has nothing to answer — the instruction below takes the burst's place — so only a reply needs
       one, and an empty burst on that path is the misuse the guard refuses. */
    const bool proactive = input.trigger == core::events::TurnTrigger::proactive;
    if (input.current.empty() && !proactive) co_return TurnOutcome{};
    const auto trace = input.trace_id;
    const auto chat_id = input.chat_id;
    /* The id a reply answers. A proactive turn has an intent's sequence instead, which is the chat's order and not a
       message, and it is sent as a reply to nothing. */
    const auto message_id = input.current.empty() ? input.sequence : input.current.back().message_id;
    /* Whose authority a tool call carries: the burst's last sender. A proactive turn has no sender, and a tool it
       asks for runs with nobody's authority, which the executor's chat scope is what protects. */
    const auto sender_user_id = input.current.empty() ? core::UserId{} : input.current.back().sender_user_id;
    const auto started = now();
    tel::Trace("brain: llm start trace={} chat={} sequence={} burst={}", trace, chat_id, input.sequence,
               input.current.size());

    /* The checkpoint's one input: the owner's explicit answer in the same chat. The pending row decides whether there is
       anything to resume or cancel; the model sees neither the nonce nor the row, and the reply text is never read
       back as the state. */
    bool owner_confirmed = false;
    if (confirmations_) {
        const auto checkpoint = co_await checkpoint_answer(
            input.current.empty() ? std::string_view{} : std::string_view{input.current.back().text}, sender_user_id,
            trace, chat_id, message_id);
        if (checkpoint.ended.has_value()) co_return *checkpoint.ended;
        owner_confirmed = checkpoint.owner_confirmed;
    }

    /* Hearing, before anything reads the burst: a voice note's words are the transcriber's, so the note becomes the
       burst's text here, and the transcript is published as `MediaTextEvent` before the prompt — the store writes it
       beside the message, and Recall reaches it months later without this turn waiting for either. The stage sits
       before the sleep gate on purpose: a deferred burst is stored as text alone, so a note the queue took would
       otherwise be answered in the morning from an empty message. A note that cannot be heard is answered with one
       fixed sentence instead of a generation over nothing — and that reply is the whole turn, because both tails read
       his words and there are none. */
    std::optional<std::string> transcript;
    const auto* note = spoken_note(input.current);
    if (note != nullptr && transcriber_ && queries_) {
        try {
            transcript = co_await transcribe_note(trace, *note, chat_id, message_id, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            tel::Debug("brain: hearing cancelled trace={}", trace);
            co_return TurnOutcome{};
        }
        if (!transcript) {
            answer_media_fallback(trace, chat_id, message_id, cancel, started);
            co_return TurnOutcome{};
        }
        input.current.back().text = *transcript;
        publish_media_text(trace, input.current.back(), core::MessageKind::voice, *transcript);
    }

    /* Seeing, the same stage for an image: a photo, a sticker or a video note's thumbnail is described before anything
    reads the burst, and the description is published the same way and for the same reasons — stored beside the message
    and embedded for a later recall, before the sleep gate so a deferred burst keeps it. Here the description does not
    replace the burst's text: an image's text stays empty, so the recall query and both tails — which read what he
    wrote — read nothing rather than a description, and the prompt gets it as its own field, with the kind a stored row
    is labelled by. A failed description is one `Warn` and the same fixed sentence a note that could not be heard gets,
    never a failed reply and never a retry: she was sent something she cannot see, and both tails would read nothing. */
    std::optional<std::string> description;
    if (const auto* image = seen_image(input.current); image != nullptr && describer_ && queries_) {
        try {
            description = co_await describe_image(trace, *image, chat_id, message_id, cancel);
        } catch (const aw::tpl::OperationCanceledException&) {
            tel::Debug("brain: seeing cancelled trace={}", trace);
            co_return TurnOutcome{};
        }
        if (!description) {
            answer_media_fallback(trace, chat_id, message_id, cancel, started);
            co_return TurnOutcome{};
        }
        publish_media_text(trace, input.current.back(), seen_message_kind(image->kind), *description);
    }

    /* The sleep gate, before the typing indicator and any generation: a message that arrives inside the shared night is
       stored and resumed when the window ends, so nothing is shown and nothing is generated now. Off unless the
       operator asked for it (`presence.defer_replies`), and a schedule that cannot be made answers now — the queue
       changes when a reply is written, never whether it is. */
    if (input.trigger == core::events::TurnTrigger::inbound && presence_.defer_replies && deferred_ &&
        activity_->state(chat_id, wall_(), std::nullopt) == ActivityState::sleeping) {
        /* The queue stores text alone, so an image about to wait carries its description as its text — the morning turn
        reads it as typed, as it reads a note's words, and never from an empty message. */
        /* ponytail: a deferred image reads as typed text to the morning turn and both tails — a kind on the queue's row */
        if (description && !input.current.empty()) input.current.back().text = *description;
        if (co_await defer_until_wake(trace, input)) co_return TurnOutcome{};
    }

    /* The gate an unrequested message needs before its first stage: if the chat is `chatting`, the conversation is
       the reply path's to continue, so this occurrence ends here — before the typing indicator, so a suppressed turn
       shows nothing at all. The state is the presence phase's one answer (`brain::IActivityEngine`), so the window is
       `presence.chatting_window_min` and the shared night has one definition with the policy's; only `chatting` is
       this gate's business, because an intent the policy allowed is refused for the night before it is published.
       One bounded read of the chat's newest message; a failed read is the store's own Error line and the turn goes
       ahead, because the store already degrades the prompt it feeds and a transient I/O error must not drop a message
       the policy allowed. */
    if (proactive) {
        auto newest = co_await memory_->recent(trace, chat_id, 1);
        if (!newest) {
            tel::Warn("proactive: activity unknown trace_id={} chat_id={} code={} — writing anyway", trace, chat_id,
                      newest.error().code_name());
        } else if (activity_->state(chat_id, wall_(), last_inbound(*newest)) == ActivityState::chatting) {
            suppress(trace, chat_id, input.sequence, core::ProactiveSuppression::activity);
            co_return TurnOutcome{};
        }
    }

    /* The typing indicator first, then the presence pause the echo already had: the reply reads as typed, not as a
       machine answering in 40 milliseconds. One of each per burst. */
    bus_->publish(core::channel::SendTypingCommand{trace, chat_id});
    const auto delay_ms = delay_policy_->pick();
    try {
        co_await sleep_(delay_ms, cancel);
    } catch (const aw::tpl::OperationCanceledException&) {
        tel::Debug("brain: llm cancelled during the presence pause trace={}", trace);
        co_return TurnOutcome{};
    }
    if (cancel.is_cancellation_requested()) co_return TurnOutcome{};

    /* Whether this burst feeds the fact store at all: the option, and the sender — only the husband's chat by
       default, because a contact's message is not his memory. The burst text is taken now, because the prompt below
       takes the messages by move, and both tails must read what he wrote rather than what the model answered. */
    const bool extract = facts_.enabled && !input.current.empty() &&
                         (facts_.extract_contacts || input.current.back().sender_user_id == husband_user_id_);
    const auto burst = burst_text(input.current);

    /* After the pause, so a save the writer is still finishing for the previous turn has landed. A failed read is
       the store's own Error line and counter; the reply goes out with the system text and the burst alone. */
    auto history = co_await memory_->recent(trace, chat_id, PromptBudget::recent_message_limit);
    if (!history) {
        tel::Warn("brain: history unavailable trace={} chat={} code={} — answering without it", trace, chat_id,
                  history.error().code_name());
    }
    /* Her last word, which a proactive turn may not repeat: the newest stored message that went out. Read here
       because the prompt takes the history next, and only a proactive turn needs it. */
    std::string last_reply;
    if (proactive && history && !history->empty()) {
        for (const auto& message : *history) {
            if (message.direction == core::MessageDirection::outgoing) {
                last_reply = message.text;
                break;
            }
        }
    }
    /* The persona the turn speaks in — the approved profile's text, else the configured `llm.system_prompt` — is
       read once here, before recall's rewrite and the prompt: the reply and its side calls then share the same static
       prefix bytes. A profile this read cannot answer is the engine's Warn and leaves `llm.system_prompt` in place. */
    co_await personality_->refresh(trace);
    const std::string persona{personality_->system_prompt(prompt_source_->current())};
    /* Recall decides once on the burst's last message: fewer than four letters or digits left after trimming (`ok`,
       an emoji, a lone `+`) skips the embedding, the search and the excerpt section. A proactive turn has no burst. */
    const bool recall_worthwhile = proactive || has_informational_content(input.current.back().text);
    if (!proactive) {
        telemetry_->recall_gate(recall_worthwhile ? core::RecallGateStatus::searched : core::RecallGateStatus::skipped);
        if (!recall_worthwhile) tel::Debug("brain: recall skipped trace={} reason=low_information", trace);
    }
    /* Recall: the query is embedded first, then the chat's newest embedded messages are ranked against it. Both are
       best-effort — a failure is one Warn and one counter and the reply simply goes out without older context. The
       embedding is kept: the Web section below searches by the same vector, so the embedding server is asked once. */
    std::vector<PromptExcerpt> excerpts;
    std::string excerpt_model;
    std::optional<core::llm::EmbeddingResponse> query_embedding;
    if (recall_worthwhile && history && !history->empty()) {
        auto query_text = recall_query_text(*history, input.current);
        if (query_text.empty()) {
            telemetry_->query_rewrite(core::QueryRewriteStatus::skipped);
        } else {
            try {
                if (const auto rewritten = co_await rewrite_recall_query(
                        trace, chat_id, query_text, !input.current.empty(),
                        input.current.empty() ? std::string_view{} : input.current.back().text, persona, cancel);
                    rewritten) {
                    query_text = *rewritten;
                }
            } catch (const aw::tpl::OperationCanceledException&) {
                tel::Debug("brain: query rewrite cancelled trace={}", trace);
                co_return TurnOutcome{};
            }
            if (cancel.is_cancellation_requested()) co_return TurnOutcome{};
            auto embedding = co_await llm_->embed(core::llm::EmbeddingRequest{.trace_id = trace, .input = query_text});
            telemetry_->embedding_request(embedding ? core::EmbeddingStatus::ok
                                                    : core::embedding_status(embedding.error().code));
            if (embedding) {
                /* ponytail: fallback vectors stay invisible until re-embedded — a backfill if rotation repeats. */
                const auto search_started = now();
                auto hits = co_await memory_->similar_messages(trace, chat_id, embedding->model, embedding->vector,
                                                               kRerankCandidates);
                telemetry_->observe_memory_search(now() - search_started);
                if (hits) {
                    telemetry_->memory_search_hits(hits->size());
                    if (!hits->empty()) {
                        const auto best = std::ranges::max_element(*hits, {}, &core::SearchHit::score);
                        telemetry_->observe_memory_search_top_score(static_cast<double>(best->score));
                    }
                    excerpt_model = embedding->model;
                    auto ordered = co_await rerank_recall(trace, chat_id, query_text, std::move(*hits));
                    excerpts = co_await expand_recall(trace, chat_id, std::move(ordered));
                } else {
                    tel::Warn("brain: recall search failed trace={} chat={} code={} — answering without it", trace,
                              chat_id, hits.error().code_name());
                }
                query_embedding = std::move(*embedding);
            } else {
                tel::Warn("brain: recall embedding failed trace={} chat={} code={} — answering without it", trace,
                          chat_id, embedding.error().code_name());
            }
        }
    } else {
        telemetry_->query_rewrite(core::QueryRewriteStatus::skipped);
    }
    if (cancel.is_cancellation_requested()) co_return TurnOutcome{};

    /* The Web section, priority 5: the chunks the store finds by the recall query's own embedding — no second call to
       the embedding server — and, when recall did not run, the search failed or answered nothing, the newest documents.
       A store failure is one Warn and the prompt without the section, never a failed reply. */
    std::vector<core::WebChunkHit> web_chunks;
    std::vector<core::web::ContentDocument> web_documents;
    if (query_embedding) {
        const auto web_started = now();
        auto chunks = co_await memory_->search_web_chunks(trace, query_embedding->model, query_embedding->vector,
                                                          core::kWebChunkHits);
        telemetry_->observe_web_search(now() - web_started);
        if (chunks) {
            telemetry_->web_search_hits(chunks->size());
            web_chunks = std::move(*chunks);
        } else {
            tel::Warn("brain: web search failed trace={} chat={} code={} — the newest documents instead", trace,
                      chat_id, chunks.error().code_name());
        }
    }
    if (web_chunks.empty()) {
        auto newest = co_await memory_->recent_web_documents(trace, PromptBudget::web_fallback_documents);
        if (newest) {
            web_documents = std::move(*newest);
        } else {
            tel::Warn("brain: web documents unavailable trace={} chat={} code={} — answering without them", trace,
                      chat_id, newest.error().code_name());
        }
    }

    /* The facts the store knows about him, at or above the floor: the prompt's "what I know" section. Best-effort like
       recall — a failed read is one Warn and the reply goes out without them. */
    std::vector<core::UserFact> facts;
    auto recalled_facts = co_await memory_->facts_for(trace, chat_id, facts_.min_confidence, PromptBudget::facts_limit);
    if (recalled_facts) {
        facts = std::move(*recalled_facts);
    } else {
        tel::Warn("brain: facts unavailable trace={} chat={} code={} — answering without them", trace, chat_id,
                  recalled_facts.error().code_name());
    }

    /* The chat's state, read once per generation and before the prompt: its label decides which approved examples fill
       the style section, so a sad turn is anchored by the words she wrote sad. The engine's read never fails — a
       missing or unusable row is the neutral baseline — so the reply is never held up by a mood. */
    const auto mood_state = co_await mood_->state(trace, chat_id);
    /* Who is speaking, read once per reply: the husband — by the configured id, or a proactive turn, which writes into
       his chat by construction — or a contact, whose standing is the attitude engine's answer. The read never fails (a
       chat with no row is the baseline, a stranger), so a contact's reply is never held up by it. */
    const bool husband_chat =
        sender_user_id == 0 ? proactive : (husband_user_id_ != 0 && sender_user_id == husband_user_id_);
    core::AttitudeLabel attitude = core::AttitudeLabel::stranger;
    if (!husband_chat) attitude = (co_await attitude_->state(trace, chat_id)).label();

    PromptRequest prompt_request;
    prompt_request.system_prompt = persona;
    prompt_request.style_examples = personality_->style_examples(mood_state.label());
    /* The same read colours the tone: the builder adds the mood's one-line guidance when the state is off the baseline
       and drops it whole when the prompt has no room. `state` answers the baseline rather than failing, so a mood the
       store could not read is one Warn inside the engine and a prompt without the section — never a failed reply. */
    prompt_request.mood = mood_state.label();
    /* The one fixed line the prompt always carries: who is speaking, and, for a contact, the standing code derived. */
    prompt_request.husband = husband_chat;
    prompt_request.attitude = attitude;
    if (history) prompt_request.history = std::move(*history);
    prompt_request.excerpts = std::move(excerpts);
    prompt_request.excerpt_model = std::move(excerpt_model);
    prompt_request.facts = std::move(facts);
    /* The Web section's input: the retrieved chunks, or the newest documents for a turn that retrieved none. */
    prompt_request.web_chunks = std::move(web_chunks);
    prompt_request.web_documents = std::move(web_documents);
    prompt_request.current = std::move(input.current);
    /* A spoken turn's own field: the transcript the builder renders as something said, with the note's length in front
       of it, instead of a tag inside his words. Empty for everything else. */
    prompt_request.transcript = std::move(transcript);
    /* A seen turn's own field, the same way: the description behind its provenance line, and nothing for a typed or
    a spoken turn. */
    prompt_request.description = std::move(description);
    /* The turn's nonce, drawn here once and handed to the builder: every frame this turn closes is tagged with it, no
    other turn's is, and it is used nowhere else — not in a log line, not in a label. */
    prompt_request.nonce = nonce_ ? nonce_() : std::string{};
    /* A turn with nothing to answer is told what to do: this is the prompt's last message, out of the
       task-instruction slot a reply leaves unspent. */
    if (proactive) prompt_request.instruction = std::string{kProactiveInstruction};
    auto prompt = prompt_->build(prompt_request);
    tel::Debug("brain: prompt trace={} messages={} selected={} tokens={} recent_cut={} current_cut={} system_cut={}",
               trace, prompt.messages.size(), prompt.record.selected_message_ids.size(), prompt.record.estimated_tokens,
               prompt.record.recent_truncated, prompt.record.current_truncated, prompt.record.system_truncated);
    /* The frames the prompt carries, by count only: the nonce, the words and the bytes are never the record's. */
    if (prompt.record.fenced_blocks > 0) {
        tel::Debug("brain: prompt fenced trace={} blocks={}", trace, prompt.record.fenced_blocks);
    }
    if (prompt.record.excerpt_frames_included > 0 || prompt.record.excerpts_truncated) {
        tel::Debug("brain: recall trace={} frames={} selected={} model='{}' cut={}", trace,
                   prompt.record.excerpt_frames_included, prompt.record.excerpt_message_ids.size(),
                   prompt.record.excerpt_model, prompt.record.excerpts_truncated);
    }
    /* Counted after the cuts: the metric is what the model was actually told, not what the store offered. The record
       stays a number — the store's own Debug line is what names a key. */
    if (prompt.record.facts_included > 0 || prompt.record.facts_truncated) {
        tel::Debug("brain: facts in prompt trace={} used={} cut={}", trace, prompt.record.facts_included,
                   prompt.record.facts_truncated);
    }
    telemetry_->facts_used(prompt.record.facts_included);
    if (prompt.record.style_examples_included > 0 || prompt.record.style_examples_truncated) {
        tel::Debug("brain: personality in prompt trace={} used={} cut={}", trace, prompt.record.style_examples_included,
                   prompt.record.style_examples_truncated);
    }
    if (prompt.record.web_chunks_included > 0 || prompt.record.web_truncated) {
        tel::Debug("brain: web in prompt trace={} included={} cut={}", trace, prompt.record.web_chunks_included,
                   prompt.record.web_truncated);
    }
    /* Always logged: the label is the one fact about the tone a reader needs, and the cut says whether the model was
       told it. */
    tel::Debug("brain: mood in prompt trace={} label={} cut={}", trace, core::mood_label_name(mood_state.label()),
               prompt.record.mood_truncated);

    /* The reply's stage, then the tails in this order: after the reply, on the same client and the same lane. A fact
       comes from what the husband wrote — never from what the model invented in the reply — and the reply is not made
       to wait for any of them. The mood proposal reads the same burst, so it judges his words too rather than grading
       the model's own answer; the standing proposal reads the exchange — his words and that reply. A failed
       generation or a failed stream skips them all, because the server that just spent its deadline is not asked
       again, and so does a proactive turn, which has no burst for any tail to read. */
    const auto sent = co_await send_reply(input, message_id, sender_user_id, std::move(prompt.messages), last_reply,
                                          owner_confirmed, cancel, started);
    if (sent.confirmation_pending) {
        if (trace_) {
            core::TurnStep step;
            step.trace_id = trace;
            step.kind = core::TurnStepKind::confirm_interrupt;
            step.status = core::TurnStepStatus::ok;
            step.tool_calls.push_back(sent.confirmation_tool);
            trace_->record(std::move(step));
        }
        co_return TurnOutcome{
            .answered = sent.answered, .confirmation_pending = true, .confirmation_tool = sent.confirmation_tool};
    }
    if (sent.answered && !burst.empty()) {
        if (extract) co_await extract_facts(trace, chat_id, message_id, burst, persona, cancel);
        co_await update_mood(trace, chat_id, burst, persona, cancel);
        /* A contact's standing moves on the exchange just published — never the husband's, and never a turn with no
           sender: his chat has no row and no proposal is made for it. */
        if (!husband_chat && sender_user_id != 0) {
            co_await assess_contact(trace, chat_id, burst, sent.published, prompt_request.nonce, persona, cancel);
        }
    }
    co_return TurnOutcome{.answered = sent.answered, .confirmation_pending = false, .confirmation_tool = {}};
}

} // namespace aw::smlq_sfw::brain
