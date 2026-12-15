/** @file reply_chunks.hpp reply_chunks, ReplyChunker, kReplyChunkMaxChars — the reply cut into the chat messages it
    is sent as */

#ifndef BRAIN_SRC_TURN_REPLY_CHUNKS_HPP
#define BRAIN_SRC_TURN_REPLY_CHUNKS_HPP

#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::brain {

/* The ceiling on one chat message, in characters as the reply's own caps count them: a code point, so a Cyrillic
   letter is one. It is far below the 4,096 units Telegram allows a message, so the channel's splitter stays the
   fallback and never the path. */
inline constexpr std::size_t kReplyChunkMaxChars = 1000;

/* The fewest characters a piece holds before a sentence end sends it while the reply is still being written: one
   message per short sentence would read as a burst, so short sentences wait for the next one. The last piece is
   whatever the reply ends with, under the gate. */
inline constexpr std::size_t kReplyChunkMinChars = 40;

/* The reply with the prompt's incoming-provenance markers removed: '[photo]', '[voice note]' (a live note also
   carries its duration, '[voice note 42 s]'), '[sticker]', '[video note]' and '[forwarded]'. The markers show what he
   sent and are never a way for her to attach anything; a reply that carries one is the model copying its own prompt.
   Matching is case-insensitive, a removed marker takes its surrounding blank run with it, and a reply that is only
   markers comes back empty. */
[[nodiscard]] std::string without_provenance_markers(std::string_view text);

/* The reply as the chat messages it is sent as, in order. A cut falls after a sentence terminator (`.`, `!`, `?`,
   `…`) that a blank or the end of the reply follows, and at a paragraph break — a blank line; a single line break
   inside a paragraph stays in the message. Each chunk keeps the terminator it ends on, and the blanks a cut falls in
   belong to neither side, so no chunk is empty or begins or ends with a blank. A sentence over the ceiling is cut at
   its last blank before the ceiling — never mid-word — and at the ceiling itself when a run has no blank. Joined,
   the chunks are the reply apart from those separator blanks. An empty or blank reply gives no chunk. Pure: nothing
   is injected and nothing is logged. */
[[nodiscard]] std::vector<std::string> reply_chunks(std::string_view reply);

/* The same cuts, read as the reply arrives: the deltas go in from the model client's thread and the pieces come out
   to the turn's coroutine, so every access is synchronized and the object is the one place the two meet. A piece is
   ready once the text a cut follows holds `kReplyChunkMinChars` characters — a sentence end is known only when the
   text after it has arrived, so the end of what was fed is never a cut — or once it reaches the ceiling, cut as the
   planner cuts it. The text still held when the reply is known whole is `rest()`: the last piece. */
class ReplyChunker final {
public:
    /* One delta of the reply, appended after the ones before it. True when it was the first: the caller's signal
       that the reply has begun to arrive. */
    bool feed(std::string_view delta);
    /* The pieces that became ready and were not taken yet, in order; moved out, so a second call answers none. */
    [[nodiscard]] std::vector<std::string> take();
    /* Whether any delta arrived: false for a turn that was asked whole and never streamed. */
    [[nodiscard]] bool begun();

    /* What is still held, as the last pieces of the reply and in order — whatever became ready and was not taken,
       then the remainder, under the minimum: call once, when the reply is known whole. Empty when nothing is. */
    [[nodiscard]] std::vector<std::string> rest();

private:
    /* Moves every piece the held text has confirmed out of it and into `ready_`; `finished` also lets the end of
       the held text be a cut. */
    void drain(bool finished);

    std::mutex mu_;
    bool begun_ = false;
    std::string held_;
    std::vector<std::string> ready_;
};

} // namespace aw::smlq_sfw::brain

#endif // BRAIN_SRC_TURN_REPLY_CHUNKS_HPP
