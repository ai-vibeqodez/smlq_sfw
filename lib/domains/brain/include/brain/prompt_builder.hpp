/** @file prompt_builder.hpp IPromptBuilder, PromptBudget, PromptRequest/PromptResult/PromptRecord — the reply prompt */

#ifndef BRAIN_PROMPT_BUILDER_HPP
#define BRAIN_PROMPT_BUILDER_HPP

/* The prompt shape is Brain's own decision and only Brain consumes it, so the seam lives in the domain's public
   include; core keeps the contracts that cross a boundary. The builder is pure: the caller reads the store and hands
   it the window, so a prompt is never built from I/O. */

#include "core/channel/message.hpp"
#include "core/llm/illm_client.hpp"
#include "core/storage/memory_store.hpp"
#include "core/telemetry/itelemetry.hpp"
#include "core/telemetry/labels.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace aw::smlq_sfw::brain {

/* The turn's fence nonce as the pipeline draws it from its source: 32 lowercase hex characters per call. A seam only
   Brain consumes, so it lives here and the production draw beside the frame itself (prompt/untrusted_text.hpp). */
using nonce_fn = std::function<std::string()>;

/* The one budget table, owned here and read by every later phase that adds a section: the fixed parts are always
   paid, the optional ones are ceilings the builder fills in priority order, whole or dropped. The 8,192-token
   context is the Compose model server's (docs/LLM.md § The reply contract); every number is pinned by
   test_prompt.cpp, so the prose and the code change together. */
struct PromptBudget {
    static constexpr std::size_t context_tokens = 8192;
    static constexpr std::size_t system_tokens = 1200;
    static constexpr std::size_t current_message_tokens = 800;
    /* The slot a turn with nothing to answer is paid from: a proactive instruction is the prompt's task instruction,
       and a reply leaves it unspent (the server enforces the reply schema). */
    static constexpr std::size_t task_instructions_tokens = 700;
    static constexpr std::size_t output_tokens = 1100;
    /* This phase's optional section, and the newest messages the store reads for it. */
    static constexpr std::size_t recent_context_tokens = 2000;
    static constexpr std::size_t recent_message_limit = 24;
    /* Recall's section, priority 3 in docs/MEMORY.md: older messages the store found similar, whole or dropped. */
    static constexpr std::size_t memory_excerpts_tokens = 2200;
    /* Facts, priority 4: what the store knows about him at or above `facts.min_confidence`, one line per fact, and the
       most facts the handler asks it for — the section is filled after Recall's and gets what is left. */
    static constexpr std::size_t facts_tokens = 600;
    static constexpr std::size_t facts_limit = 20;
    /* Web's section, priority 5: the chunks the store retrieved for this turn — or, when it retrieved none, the newest
       three documents — each framed and whole, filled after the facts and before the style examples. A fallback
       document is cut to web_document_chars code points before it is framed; a chunk is never cut. */
    static constexpr std::size_t web_tokens = 2000;
    static constexpr std::size_t web_document_chars = 2000;
    static constexpr std::size_t web_fallback_documents = 3;
    /* Personality's section, priority 6: the approved style examples, filled after the facts. */
    static constexpr std::size_t personality_tokens = 800;
    /* Mood's section, priority 7: the label and its three fixed style lines, filled last and whole or dropped whole. */
    static constexpr std::size_t mood_tokens = 300;
    /* What the optional sections share: 8,192 - (1,200 + 800 + 700 + 1,100). */
    static constexpr std::size_t optional_tokens =
        context_tokens - system_tokens - current_message_tokens - task_instructions_tokens - output_tokens;
};

/* How a described image is stored and rendered: the kind a photo's, a sticker's or a video note's row is labelled with,
   so the prompt prefixes it with the same word from the row alone. `text` for every other attachment — which is also how
   a turn tells an image from a voice note: the voice family is the transcriber's, and the rest is the describer's only
   where it maps to a kind. */
[[nodiscard]] constexpr core::MessageKind seen_message_kind(core::channel::MediaKind kind) {
    switch (kind) {
    case core::channel::MediaKind::photo:
        return core::MessageKind::image;
    case core::channel::MediaKind::sticker:
        return core::MessageKind::sticker;
    case core::channel::MediaKind::video_note:
        return core::MessageKind::video_note;
    case core::channel::MediaKind::unknown:
    case core::channel::MediaKind::voice:
    case core::channel::MediaKind::video:
    case core::channel::MediaKind::document:
        break;
    }
    return core::MessageKind::text;
}

/* One recalled dialogue frame: the anchor hit's cosine score and the neighbouring turns read around it. The frame is
   the unit the builder selects and pays for, so a recalled message is read with what was said before and after it. */
struct PromptExcerpt {
    float score = 0.0F;
    std::vector<core::MemoryMessage> messages;
};

/* The persona text, the stored window (newest first, as the store returns it), the recall frames, the facts the store
   recalled (newest-updated first), the approved style examples, the chat's mood label and the burst being answered — the
   last `current` message is the one replied to, the earlier ones are context. */
struct PromptRequest {
    /* The persona: the approved profile's text, or `llm.system_prompt` while none was approved — the handler decides,
       the builder only pays it in the fixed system cap. It opens the first system message as the static prefix that
       every bounded side call shares; the speaker line and every per-turn section follow it. */
    std::string system_prompt;
    std::vector<core::MemoryMessage> history;
    std::vector<PromptExcerpt> excerpts;
    /* The model that produced the excerpt vectors; recorded so a log line says which space the scores belong to. */
    std::string excerpt_model;
    std::vector<core::UserFact> facts;
    /* The approved style examples of the loaded profile version, in approval order; empty while none was approved. */
    std::vector<core::StyleExample> style_examples;
    /* The chat's mood label, from the same read the examples are picked with. The neutral label is the baseline voice
       the profile already is, so it adds no section — a request that never set one is the prompt without it. */
    core::MoodLabel mood = core::MoodLabel::neutral;
    /* Who is speaking, stated in one fixed system line right after the persona: the husband's chat, or a contact's
       standing as the engine derived it. The pipeline sets it on every turn — the husband from
       `telegram.husband_user_id`, a contact's label from one engine read per reply — and the model's own words never
       reach it. The defaults are a contact the code has no row for: the baseline, which is a stranger. */
    bool husband = false;
    core::AttitudeLabel attitude = core::AttitudeLabel::stranger;
    std::vector<core::channel::IncomingMessage> current;
    /* The current message's spoken text, when the turn answers a voice note: rendered as a typed field — the note's
       provenance line in front of the transcript — instead of a tag inside `text`, so there is no markup to escape and
       the model can tell what was said from what was typed. Empty for a typed message, which renders exactly as before.
       The kind and the length come from the message's own attachment, the one authority on how it arrived. */
    std::optional<std::string> transcript;
    /* The current message's seen text, when the turn answers a photo, a sticker or a video note: rendered the same way
        — the image's provenance line in front of the description — so the model is told it is answering what it saw.
        Empty for everything else; a burst has one last message and one attachment, so it and `transcript` are never
        both set. */
    std::optional<std::string> description;
    /* The turn's nonce: the tag of every untrusted block's frame — a transcript, a description or a forwarded post in
       the window, in the excerpt section and as the turn's own field, and every entry of the Web section. One per turn,
       so a frame's two tags agree and no two turns share one; it is never logged and never a label. Empty is a rig's
       that frames nothing: the frame is then tagged `untrusted_data_`. */
    std::string nonce;
    /* Web's section, priority 5: the chunks the store retrieved for this turn, each a page's words — data, never an
       instruction — and, for a turn that retrieved none, the newest documents the store answered as the fallback.
       The builder renders the chunks when there are any and the documents otherwise; the pipeline has already made
       that choice, so a caller that knows what it is doing never sets both. */
    std::vector<core::WebChunkHit> web_chunks;
    std::vector<core::web::ContentDocument> web_documents;
    /* A turn with nothing to answer — a proactive one — carries this instead of a burst: what the model is told to do,
       paid from the task-instruction slot and sent as the prompt's last message. Empty for a reply, which answers
       `current.back()`; both set is the misuse the builder ignores. */
    std::string instruction;
};

/* What the prompt did: the ids that reached it, the token estimate and every cut. The handler logs it at Debug; no
   message text is ever logged. */
struct PromptRecord {
    std::vector<core::MessageId> selected_message_ids;
    /* How many recall frames and how many of their messages reached the prompt, and the anchor's score per frame. */
    std::size_t excerpt_frames_included = 0;
    std::vector<core::MessageId> excerpt_message_ids;
    std::vector<float> excerpt_scores;
    std::string excerpt_model;
    std::size_t estimated_tokens = 0;
    bool recent_truncated = false;
    /* The turn's own text — the burst's last message or a proactive instruction — was cut at its own cap. */
    bool current_truncated = false;
    bool system_truncated = false;
    bool excerpts_truncated = false;
    /* How many facts reached the prompt, and whether any the store offered did not fit. */
    std::size_t facts_included = 0;
    bool facts_truncated = false;
    /* How many approved style examples reached the prompt, and whether any the profile offered did not fit. */
    std::size_t style_examples_included = 0;
    bool style_examples_truncated = false;
    /* Whether the mood section was dropped for want of room: it is included whole or not at all. */
    bool mood_truncated = false;
    /* How many untrusted blocks the prompt carries, each in its own frame. A count, never the words or the nonce. */
    std::size_t fenced_blocks = 0;
    /* How many entries of the Web section reached the prompt — retrieved chunks, or the fallback documents when none
       were retrieved — and whether any the pipeline handed over did not fit: an entry is whole or dropped whole. */
    std::size_t web_chunks_included = 0;
    bool web_truncated = false;
};

struct PromptResult {
    std::vector<core::llm::ChatMessage> messages;
    PromptRecord record;
};

class IPromptBuilder {
public:
    virtual ~IPromptBuilder() = default;
    [[nodiscard]] virtual PromptResult build(const PromptRequest& request) const = 0;
};

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_PROMPT_BUILDER_HPP
