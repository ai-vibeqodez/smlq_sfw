/** @file memory_store.hpp IMemoryStore, MemoryMessage, MessageDirection, SearchHit, UserFact, StyleExample,
    ProfileVersion, PersonalityProfile, MoodRecord, AttitudeRecord — the durable memory contract: the conversation, the
    facts Brain knows about it, the approved personality it speaks in, the mood of one chat and a contact's standing */

#ifndef CORE_STORAGE_MEMORY_STORE_HPP
#define CORE_STORAGE_MEMORY_STORE_HPP

/* The conversation as a query on an injected interface: Brain asks for the newest messages of a chat, or for the
   older ones similar to a query, and gets them or an Error. It never sees SQL, a connection or a schema, so the
   SQLite implementation stays behind the seam and the PostgreSQL migration remains a later change of one module. The
   app's MemoryWriter is the writer: every accepted message and every delivered reply arrives here through the bus,
   not through Brain, and its embedding follows in a second call. */

#include "core/error.hpp"
#include "core/types.hpp"
#include "core/web/iweb_content_source.hpp"

#include <aw/tpl/threading/tasks/task.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace aw::smlq_sfw::core {

/* Which way a stored message went. The prompt builder maps it to the chat role: incoming is the other person,
   outgoing is the bot. */
enum class MessageDirection : std::uint8_t { incoming, outgoing };

/* What a stored turn is. A typed message already carries its text when it is stored; a voice note or a photo is
   stored as an empty placeholder and its normalized text — the transcript, the description — follows from the
   feature that produced it. `forwarded` is a text post the channel marked as third-party words, so a prompt renders
   it as data and never as something he typed. `text` is the kind no feature filled in, so a reader that does not know
   a kind's spelling renders the row the way it always did. */
enum class MessageKind : std::uint8_t { text, voice, image, sticker, video_note, forwarded };

/* One stored turn. `created_at` is the message's own date (Telegram's `date_`, UTC), not the moment it was written:
   it is the ordering and retention key. `source` is "live" for a message the bot saw and "imported" for a Telegram
   JSON export (History import); the store writes it and reads it back unchanged. `kind` is how the message arrived
   and is what a prompt renders its provenance from: the text of a media message is a transcript or a description,
   never something he typed. */
struct MemoryMessage {
    ChatId chat_id{};
    MessageId message_id{};
    UserId sender_user_id{};
    MessageDirection direction = MessageDirection::incoming;
    std::string text;
    Timestamp created_at;
    std::string source{"live"};
    MessageKind kind = MessageKind::text;
};

/* One result of a semantic search: the stored turn and its cosine similarity to the query, 1.0 for identical
   directions. Best score first, as the store returns them. */
struct SearchHit {
    MemoryMessage message;
    float score = 0.0F;
};

/* One thing the bot knows about a chat: a key, the value it stands for, how sure the extraction was and where it came
   from. The store keys it by `(chat_id, key)`, so a new value updates the row instead of appending a second, and a
   write less confident than the stored one changes nothing. `updated_at` is the store's own UTC clock (the
   embeddings' `created_at` rule), so no caller needs a clock: a writer leaves it default and a reader gets it back.
   `source_message_id` is absent when the message behind a fact was not kept. */
struct UserFact {
    ChatId chat_id{};
    std::string key;
    std::string value;
    double confidence = 0.0;
    std::optional<MessageId> source_message_id;
    Timestamp updated_at;
};

/* One approved style example: a piece of writing the personality may imitate, and the mood label it was approved for
   — empty means any mood, otherwise one of `sad`, `neutral` and `happy`. The prompt carries the text and nothing else;
   it is stored already redacted, and the store never interprets either field: the tag is matched against a label's
   spelling by Brain, so an unknown one is used last rather than refused by a read. */
struct StyleExample {
    std::string text;
    std::string mood;
};

/* One approved personality version: the persona text and the moment an operator approved it. Version 0 is never
   stored — it is the fallback `llm.system_prompt` a reader answers with while no version exists. A profile is
   append-only: a change is the next version, so the table is the audit trail and no row is ever rewritten. */
struct ProfileVersion {
    std::int64_t version = 0;
    std::string system_prompt;
    Timestamp approved_at;
};

/* A version with the examples approved alongside it: what a read answers and what the reply path builds on. */
struct PersonalityProfile {
    ProfileVersion version;
    std::vector<StyleExample> examples;
};

/* One chat's mood as the row holds it: the three components before Brain's bounds are applied, and the instant the
   engine last wrote them. Unlike a fact's `updated_at`, this one is the caller's: the return-toward-baseline step is
   measured from it, so the engine's own clock is what must be stored and read back. */
struct MoodRecord {
    ChatId chat_id{};
    double valence = 0.0;
    double arousal = 0.0;
    double energy = 0.0;
    Timestamp updated_at;
};

/* One contact's standing as the row holds it: two numbers before Brain's bounds are applied, and the instant the engine
    last wrote them. `updated_at` is the caller's for the same reason a mood's is — the relax step is measured from it.
    A chat with no row is the baseline `(0, 0)`, which is a stranger. */
struct AttitudeRecord {
    ChatId chat_id{};
    double closeness = 0.0;
    double trust = 0.0;
    Timestamp updated_at;
};

/* One stored note: a reference snippet the user asked to keep, the chat's own reference data rather than a message.
   `id` is the row's identity, because a search merges keyword and semantic hits by it, and `text` is the note whole —
   a reader that shows it does its own truncation. */
struct Note {
    std::int64_t id = 0;
    std::string text;
};

/* One result of the semantic note search: the note and its cosine similarity to the query, best score first. */
struct NoteHit {
    Note note;
    float score = 0.0F;
};

/* A semantic search never scans the whole conversation: it ranks the newest kSearchCandidates messages of one chat
   that carry an embedding of the query's model and dimension, and returns the best kSearchHits of them. Both are
   contract numbers, pinned by docs/MEMORY.md and storage_test.cpp. */
inline constexpr std::size_t kSearchCandidates = 32;
inline constexpr std::size_t kSearchHits = 8;

/* The note store's own bounds, pinned by docs/MEMORY.md and notes_store_test.cpp: the text is 1..kMaxNoteChars code
   points, a chat keeps at most kMaxNotesPerChat notes, and the semantic search ranks the newest
   kNoteSearchCandidates of the chat that carry an embedding of the query's kind. All are contract numbers, not
   settings. */
inline constexpr std::size_t kMaxNoteChars = 2'000;
inline constexpr std::size_t kMaxNotesPerChat = 500;
inline constexpr std::size_t kNoteSearchCandidates = 500;

/* One result of the web chunk search: the chunk the store ranked against the query, with the address and the title of
   the document it came from and its cosine similarity. Best score first, as the store returns them. The text is data
   a page authored, never an instruction: the prompt frames it. */
struct WebChunkHit {
    std::string text;
    std::string source_url;
    std::string title;
    float score = 0.0F;
};

/* The web search's bounds, pinned by docs/MEMORY.md and web_store_test.cpp: it ranks the newest kWebSearchCandidates
 * embedded chunks of every document and answers the best kWebChunkHits. */
inline constexpr std::size_t kWebSearchCandidates = 2'000;
inline constexpr std::size_t kWebChunkHits = 8;

/* One provider's usage on one UTC day. The store keeps the additive columns — prompt, completion and embedding
   tokens and the estimated cost in integer micro-units — under `(provider, day)`; no key, endpoint, prompt or answer
   has a column. A row the caller reads back is the day's totals, and an add is atomic in the store. */
struct ProviderUsage {
    std::int64_t prompt_tokens = 0;
    std::int64_t completion_tokens = 0;
    std::int64_t embedding_tokens = 0;
    std::int64_t cost_micros = 0;
};

/* The durable conversation, independent of the database behind it. Every method can fail — the store is I/O — and
   returns `std::expected` with a stable `core::ErrorCode`, logged before it is returned. */
class IMemoryStore {
public:
    virtual ~IMemoryStore() = default;

    /* Stores one message, idempotent by (chat_id, message_id): a redelivery after a restart succeeds and keeps the
       one row. A write that fails is the caller's to log-and-continue; it never blocks a reply. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>> save(TraceId trace_id,
                                                                                           MemoryMessage message) = 0;

    /* Stores the normalized text of a media message beside the row its arrival already wrote: it updates that row's
       text and kind, or inserts the row when the text won the race with the message subscription. The two writes are
       unordered, so this is an upsert by `(chat_id, message_id)` and never a plain update; everything else in
       `message` is the arrival's own and is only used by the insert. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    attach_media_text(TraceId trace_id, MemoryMessage message) = 0;

    /* Attaches an embedding to an already stored message, keyed by its row. Called after `save` committed, so a
       failed embedding never rolls the message back; a message that is no longer there is a silent no-op. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    save_embedding(TraceId trace_id, ChatId chat_id, MessageId message_id, std::string model,
                   std::vector<float> vector) = 0;

    /* The newest `limit` messages of one chat, newest first. The caller reverses what it needs in chronological
       order; the query is the index's own order. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<MemoryMessage>, Error>>
    recent(TraceId trace_id, ChatId chat_id, std::size_t limit) = 0;

    /* The best `limit` stored messages of one chat by cosine similarity to `query`, over the newest
       kSearchCandidates embedded rows only. A row whose model or dimension differs from the query's is skipped,
       never compared. `limit` beyond the candidate window returns at most what the window holds. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<SearchHit>, Error>>
    similar_messages(TraceId trace_id, ChatId chat_id, std::string model, std::vector<float> query,
                     std::size_t limit) = 0;

    /* A recalled message read with its dialogue: the anchor and at most `before`/`after` neighbours of the same chat,
       chronological by `(created_at, message_id)`. A missing anchor — retention may have removed it between the search
       and this read — is an empty answer, not an error; another chat is never read. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<MemoryMessage>, Error>>
    context_around(TraceId trace_id, ChatId chat_id, MessageId message_id, std::size_t before, std::size_t after) = 0;

    /* Deletes every stored message dated before `cutoff` and returns how many rows went. Retention's only
       destructive call; it runs nightly on the app's schedule, and the embeddings cascade with their rows. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::size_t, Error>>
    remove_older_than(TraceId trace_id, Timestamp cutoff) = 0;

    /* Stores one fact, keyed by `(chat_id, key)`: a new value replaces the row's value and confidence, and a write
       whose confidence is lower than the stored one leaves the stored value and confidence in place — the more
       confident answer wins. A confidence outside 0..1 is refused with `fact_confidence_invalid` before any
       statement runs, never clamped. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>> upsert_fact(TraceId trace_id,
                                                                                                  UserFact fact) = 0;

    /* At most `limit` facts of one chat at or above `min_confidence`, newest-updated first. `min_confidence` outside
       0..1 is `fact_confidence_invalid` before any statement runs; the floor is the prompt's setting, never a
       threshold the caller applies to rows it already has. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<UserFact>, Error>>
    facts_for(TraceId trace_id, ChatId chat_id, double min_confidence, std::size_t limit) = 0;

    /* The newest approved personality profile with its examples, or nullopt while none was approved — a store with
       no profile is the ordinary first run, not a failure. There is no update: an approval appends the next
       version, so a reply always reads one whole profile and its history stays auditable. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<PersonalityProfile>, Error>>
    current_personality(TraceId trace_id) = 0;

    /* Appends one approved version and its examples in one transaction, so a version never appears with half its
       examples. `version` is the number the approval computed from `current_personality`; a number already stored is
       refused by the primary key rather than overwriting an approved record. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    save_personality_profile(TraceId trace_id, ProfileVersion version, std::vector<StyleExample> examples) = 0;

    /* The mood row of one chat, or nullopt while the chat has none — the ordinary first message, not a failure. The
       engine applies its own bounds and decides what an unusable row means, so the store answers the numbers it
       holds; only the row's own form (its `updated_at`) is the schema error here. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<MoodRecord>, Error>>
    mood_state(TraceId trace_id, ChatId chat_id) = 0;

    /* Writes one chat's mood, replacing the row it had: one row per chat, so a write never appends. `updated_at` is
       bound as given, because it is the engine's clock on the next step. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    save_mood_state(TraceId trace_id, MoodRecord record) = 0;

    /* The standing row of one contact's chat, or nullopt while the chat has none — the ordinary first message, not a
       failure. As with a mood, the store answers the numbers it holds and Brain owns their bounds; only the row's own
       form (its `updated_at`) is the schema error here. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<AttitudeRecord>, Error>>
    attitude(TraceId trace_id, ChatId chat_id) = 0;

    /* Writes one contact's standing, replacing the row it had: one row per chat, so a write never appends and one
       contact's conduct never moves another's. `updated_at` is bound as given, because it is the engine's clock on the
       next relax step. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    save_attitude(TraceId trace_id, AttitudeRecord record) = 0;

    /* Stores one note of one chat and answers its row id. The text is 1..2,000 code points — empty or longer is
       `note_text_invalid` before any statement runs, never truncated — and a chat past kMaxNotesPerChat is
       `note_limit_reached`. A note is the chat's reference data, never a message: it is not logged and retention never
       deletes it. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::int64_t, Error>>
    save_note(TraceId trace_id, ChatId chat_id, std::string text) = 0;

    /* Attaches an embedding to an already stored note, keyed by its row, so a note can be found by meaning as well as
       by keyword. Called after `save_note` committed; a failed embedding leaves the note searchable by keyword. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    save_note_embedding(TraceId trace_id, std::int64_t note_id, std::string model, std::vector<float> vector) = 0;

    /* At most `limit` notes of one chat whose text contains `needle`, newest first. The keyword match is a `LIKE`
       scan, ASCII case-insensitive only — the ceiling docs/DEBT.md records — and `%`, `_` and `\` in the needle are
       matched literally. An empty needle or a zero limit answers none. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<Note>, Error>>
    notes_matching(TraceId trace_id, ChatId chat_id, std::string needle, std::size_t limit) = 0;

    /* The best `limit` notes of one chat by cosine similarity to `query`, over the newest kNoteSearchCandidates
       embedded notes only. A note whose stored model or dimension differs from the query's is skipped, never compared. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<NoteHit>, Error>>
    similar_notes(TraceId trace_id, ChatId chat_id, std::string model, std::vector<float> query, std::size_t limit) = 0;

    /* Stores one web document — metadata and an excerpt, never a page — under a hash of its canonical address, unless
       the store already holds it: a row of the same address fetched at or after `dedup_cutoff` is a repeat inside the
       window `web.dedup_minutes` names, and a row of the same address with an unchanged excerpt is the same document
       whatever its age. Either way nothing is written and the answer is empty; a new address, or a changed excerpt
       outside the window, is a new row and its id. The cutoff is the poll's clock, so a test never needs the store's. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<std::int64_t>, Error>>
    save_web_document(TraceId trace_id, web::ContentDocument document, Timestamp dedup_cutoff) = 0;

    /* The newest `limit` stored web documents, newest first; a zero limit answers none. `canonical_url` comes back
       empty: the address is kept hashed, as the dedup key, and `source_url` is the provenance a reader shows. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<web::ContentDocument>, Error>>
    recent_web_documents(TraceId trace_id, std::size_t limit) = 0;

    /* Stores a document's chunks under its row, in order, and answers their ids in that order — one transaction, so
       a document never appears with half its chunks. The chunks go with the document when it is deleted. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<std::int64_t>, Error>>
    save_web_chunks(TraceId trace_id, std::int64_t document_id, std::vector<std::string> chunks) = 0;

    /* Attaches an embedding to an already stored chunk, keyed by its row, so a turn can find it by meaning. Called
       after `save_web_chunks` committed; a failed embedding leaves the chunk stored and simply never retrieved. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    save_web_chunk_embedding(TraceId trace_id, std::int64_t chunk_id, std::string model, std::vector<float> vector) = 0;

    /* The best `limit` chunks of every stored document by cosine similarity to `query`, over the newest
       kWebSearchCandidates embedded chunks only. A chunk whose model or dimension differs from the query's is skipped,
       never compared, and so is a BLOB of the wrong length. `limit` beyond the candidate window returns at most what
       the window holds. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<WebChunkHit>, Error>>
    search_web_chunks(TraceId trace_id, std::string model, std::vector<float> query, std::size_t limit) = 0;

    /* One provider's usage for the UTC `day`, or nullopt while it has none — the ordinary state before its first
       call, not a failure. The caller names the day from its injected clock, so a test needs no clock here. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::optional<ProviderUsage>, Error>>
    provider_usage(TraceId trace_id, std::string provider, std::string day) = 0;

    /* Adds one successful call's usage to `(provider, day)` in one statement, creating the row when it is the first.
       A failed write is the caller's to report and never undoes the call that already succeeded. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<void, Error>>
    add_provider_usage(TraceId trace_id, std::string provider, std::string day, ProviderUsage usage) = 0;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_STORAGE_MEMORY_STORE_HPP
