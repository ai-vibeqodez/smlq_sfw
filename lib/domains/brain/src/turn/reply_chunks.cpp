/** @file reply_chunks.cpp The reply cut at sentence and paragraph boundaries, never mid-word, under a 1,000-character
    ceiling — read whole, or as it arrives */

#include "turn/reply_chunks.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace {

/* U+2026, the one terminator that is not ASCII, by its three bytes: no compiler's code page can change them. */
constexpr std::string_view kEllipsis = "\xE2\x80\xA6";

/* Two line breaks in one run of blanks make a blank line, which is a paragraph break. */
constexpr std::size_t kParagraphBreaks = 2;

enum class Kind : std::uint8_t { blank, terminator, other };

/* A continuation byte belongs to the character before it, so a character is a byte that is not one: the way the
   reply's own caps and the channel's splitter count them. */
bool is_continuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}

/* The characters in `text`. */
std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char byte) { return !is_continuation(byte); }));
}

/* The byte after the character that starts at `at`. */
std::size_t glyph_end(std::string_view text, std::size_t at) {
    std::size_t end = at + 1;
    while (end < text.size() && is_continuation(text.at(end)))
        ++end;
    return end;
}

Kind kind_at(std::string_view text, std::size_t at) {
    const auto lead = static_cast<unsigned char>(text.at(at));
    const bool blank = lead == ' ' || lead == '\t' || lead == '\n' || lead == '\r' || lead == '\f' || lead == '\v';
    if (blank) return Kind::blank;
    if (lead == '.' || lead == '!' || lead == '?') return Kind::terminator;
    return text.substr(at).starts_with(kEllipsis) ? Kind::terminator : Kind::other;
}

/* A piece of the reply between two natural cuts, [begin, end): it begins and ends on a non-blank character. */
struct Span {
    std::size_t begin;
    std::size_t end;
};

/* The reply's pieces between its sentence ends and paragraph breaks, before the ceiling is applied. */
std::vector<Span> spans(std::string_view reply) {
    std::vector<Span> out;
    std::size_t begin = 0;
    std::size_t end = 0;
    bool open = false;
    bool closed = false;    /* the piece's last character is a terminator */
    std::size_t blanks = 0; /* the blanks since that character */
    std::size_t breaks = 0; /* and the line breaks among them */
    for (std::size_t at = 0; at < reply.size(); at = glyph_end(reply, at)) {
        const Kind kind = kind_at(reply, at);
        if (kind == Kind::blank) {
            ++blanks;
            if (reply.at(at) == '\n') ++breaks;
            continue;
        }
        /* The blanks before this character end the piece when a sentence ended before them — a terminator another
         * character closes at once is no end — or when they hold a blank line. */
        const bool sentence_end = closed && blanks > 0;
        if (open && (sentence_end || breaks >= kParagraphBreaks)) {
            out.push_back(Span{begin, end});
            open = false;
        }
        blanks = 0;
        breaks = 0;
        if (!open) begin = at;
        open = true;
        end = glyph_end(reply, at);
        closed = kind == Kind::terminator;
    }
    if (open) out.push_back(Span{begin, end});
    return out;
}

/* The byte after the `count`-th character from `at`, on a character's edge. */
std::size_t chars_end(std::string_view text, std::size_t at, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index)
        at = glyph_end(text, at);
    return at;
}

/* The byte after the word that starts at `at`: the first blank or `limit`, whichever comes first. */
std::size_t word_end(std::string_view text, std::size_t at, std::size_t limit) {
    while (at < limit && kind_at(text, at) != Kind::blank)
        at = glyph_end(text, at);
    return at;
}

/* Where the first chunk of [begin, end) ends: after the last whole word that fits under the ceiling, blanks
   included — and the ceiling itself for a run with no word that fits, the last resort. */
std::size_t ceiling_cut(std::string_view text, std::size_t begin, std::size_t end) {
    std::size_t cut = begin; /* after the last whole word that fits; still `begin` when none does */
    std::size_t chars = 0;   /* the characters from `begin` up to the next word, blanks included */
    for (std::size_t at = begin; at < end;) {
        const std::size_t word = word_end(text, at, end);
        if (word == at) { /* a blank */
            ++chars;
            at = glyph_end(text, at);
            continue;
        }
        const std::size_t width = code_points(text.substr(at, word - at));
        if (chars + width > kReplyChunkMaxChars) break;
        chars += width;
        cut = word;
        at = word;
    }
    if (cut == begin) cut = chars_end(text, begin, kReplyChunkMaxChars);
    return cut;
}

/* The piece as chunks under the ceiling: one when it fits, else as many whole words as fit — the last blank before
   the ceiling is the cut — and the ceiling itself for a run without a blank. */
void append_under_ceiling(std::string_view reply, std::size_t begin, std::size_t end, std::vector<std::string>& out) {
    for (std::size_t start = begin; start < end;) {
        const std::size_t cut = ceiling_cut(reply, start, end);
        out.emplace_back(reply.substr(start, cut - start));
        /* The blanks at the cut belong to neither chunk. */
        start = cut;
        while (start < end && kind_at(reply, start) == Kind::blank)
            start = glyph_end(reply, start);
    }
}

/* ASCII case-insensitive equality: the markers are the prompt's own Latin spelling, and a model that capitalises a
   marker copied it just the same. */
bool ascii_iequals(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t at = 0; at < left.size(); ++at) {
        char a = left.at(at);
        char b = right.at(at);
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}

/* What sits between the brackets of one of the prompt's incoming-provenance markers. */
bool is_provenance_marker(std::string_view body) {
    constexpr std::array<std::string_view, 5> kPlain{"photo", "voice note", "sticker", "video note", "forwarded"};
    for (const auto marker : kPlain) {
        if (ascii_iequals(body, marker)) return true;
    }
    /* A live voice note also carries its duration: '[voice note 42 s]'. */
    constexpr std::string_view kPrefix{"voice note "};
    constexpr std::string_view kSuffix{" s"};
    if (body.size() <= kPrefix.size() + kSuffix.size()) return false;
    if (!ascii_iequals(body.substr(0, kPrefix.size()), kPrefix) ||
        !ascii_iequals(body.substr(body.size() - kSuffix.size()), kSuffix)) {
        return false;
    }
    return std::ranges::all_of(body.substr(kPrefix.size(), body.size() - kPrefix.size() - kSuffix.size()),
                               [](char glyph) { return glyph >= '0' && glyph <= '9'; });
}

/* The blanks that frame a removed marker, all of them when the marker stood alone. */
bool is_blank(char glyph) {
    return glyph == ' ' || glyph == '\t' || glyph == '\n' || glyph == '\r' || glyph == '\f' || glyph == '\v';
}

} // namespace

std::string without_provenance_markers(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool removed = false;
    for (std::size_t at = 0; at < text.size();) {
        if (text.at(at) == '[') {
            const auto close = text.find(']', at + 1);
            if (close != std::string_view::npos && is_provenance_marker(text.substr(at + 1, close - at - 1))) {
                removed = true;
                at = close + 1;
                continue;
            }
        }
        out.push_back(text.at(at));
        ++at;
    }
    if (!removed) return std::string{text};

    std::size_t first = 0;
    while (first < out.size() && is_blank(out.at(first)))
        ++first;
    std::size_t last = out.size();
    while (last > first && is_blank(out.at(last - 1)))
        --last;
    std::string cleaned;
    cleaned.reserve(last - first);
    bool horizontal_blank = false;
    for (std::size_t at = first; at < last; ++at) {
        const auto glyph = out.at(at);
        if (glyph == ' ' || glyph == '\t') {
            if (!horizontal_blank) cleaned.push_back(glyph);
            horizontal_blank = true;
        } else {
            cleaned.push_back(glyph);
            horizontal_blank = false;
        }
    }
    return cleaned;
}

std::vector<std::string> reply_chunks(std::string_view reply) {
    std::vector<std::string> chunks;
    for (const auto& span : spans(reply))
        append_under_ceiling(reply, span.begin, span.end, chunks);
    return chunks;
}

bool ReplyChunker::feed(std::string_view delta) {
    std::scoped_lock lock(mu_);
    const bool first = !begun_;
    begun_ = true;
    held_.append(delta);
    drain(false);
    return first;
}

bool ReplyChunker::begun() {
    std::scoped_lock lock(mu_);
    return begun_;
}

std::vector<std::string> ReplyChunker::take() {
    std::scoped_lock lock(mu_);
    return std::exchange(ready_, {});
}

std::vector<std::string> ReplyChunker::rest() {
    std::scoped_lock lock(mu_);
    drain(true);
    while (!held_.empty() && kind_at(held_, held_.size() - 1) == Kind::blank)
        held_.pop_back();
    if (!held_.empty()) ready_.push_back(std::exchange(held_, {}));
    return std::exchange(ready_, {});
}

/* One piece per loop: the shortest start of the held text that ends on a cut the text after it confirmed and holds
   the minimum — short sentences in front of it included, with the blanks between them kept. A cut is the end of
   every chunk but the last, because a sentence end is known only once what follows it has arrived; a whole reply
   makes its own end one. */
void ReplyChunker::drain(bool finished) {
    for (;;) {
        const auto chunks = reply_chunks(held_);
        std::size_t cuts = chunks.size();     /* every end of a whole reply is a cut */
        if (!finished && cuts > 0) cuts -= 1; /* while it streams, the last chunk's end is still open */
        std::size_t offset = 0;               /* the byte where the chunk being weighed ends */
        std::size_t cut = 0;                  /* the first end holding the minimum; still 0 when none does */
        for (std::size_t index = 0; index < cuts; ++index) {
            offset = held_.find(chunks.at(index), offset) + chunks.at(index).size();
            if (code_points(std::string_view{held_}.substr(0, offset)) >= kReplyChunkMinChars) {
                cut = offset;
                break;
            }
        }
        if (cut == 0) break;
        std::string piece = held_.substr(0, cut);
        /* The minimum can carry the piece past the ceiling — a short sentence in front of one the ceiling cuts — so
         * the cut moves back to the last whole word that fits. */
        if (code_points(piece) > kReplyChunkMaxChars) piece.resize(ceiling_cut(piece, 0, piece.size()));
        const std::size_t length = piece.size();
        ready_.push_back(std::move(piece));
        /* The blanks at the cut belong to neither piece. */
        std::size_t start = length;
        while (start < held_.size() && kind_at(held_, start) == Kind::blank)
            start = glyph_end(held_, start);
        held_.erase(0, start);
    }
}

} // namespace aw::smlq_sfw::brain
