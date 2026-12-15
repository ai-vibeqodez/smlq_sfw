/** @file test_reply_chunks.cpp the reply's cut into chat messages: the sentence ends, the blank line, the
    1,000-character ceiling and its whole-word cut, a character counted as a code point, no punctuation, a blank
    reply, the chunks joined back into the reply — and the same cuts read as the reply arrives: a piece leaves at its
    forty characters, the ceiling while it streams, and the remainder as the last piece */

#include "turn/reply_chunks.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace brain = aw::smlq_sfw::brain;

namespace {

using Chunks = std::vector<std::string>;

/* U+2026 HORIZONTAL ELLIPSIS: the one terminator that is not ASCII, by its three bytes. */
constexpr std::string_view kEllipsis = "\xE2\x80\xA6";

/* U+0436 CYRILLIC SMALL LETTER ZHE: two bytes, one character. */
constexpr std::string_view kZhe = "\xD0\xB6";

std::string repeat(std::string_view unit, std::size_t times) {
    std::string out;
    out.reserve(unit.size() * times);
    for (std::size_t index = 0; index < times; ++index)
        out.append(unit);
    return out;
}

/* A character as the caps count them: a byte that continues another is not one. */
std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return (static_cast<unsigned char>(byte) & 0xC0) != 0x80; }));
}

/* The text with every blank removed: what the joined chunks give back. */
std::string without_blanks(std::string_view text) {
    std::string out;
    for (const char byte : text) {
        if (byte != ' ' && byte != '\t' && byte != '\n' && byte != '\r') out.push_back(byte);
    }
    return out;
}

} // namespace

TEST_CASE("brain: a reply is cut after each sentence terminator", "[brain][chunks]") {
    REQUIRE(brain::reply_chunks("One. Two! Three?") == Chunks{"One.", "Two!", "Three?"});

    /* The ellipsis is a terminator, and the one the reply ends on is kept like any other. */
    const std::string ellipsis{kEllipsis};
    REQUIRE(brain::reply_chunks("Well" + ellipsis + " maybe" + ellipsis) ==
            Chunks{"Well" + ellipsis, "maybe" + ellipsis});

    /* A terminator the next character closes is kept whole with its sentence. */
    REQUIRE(brain::reply_chunks("Really?! Yes.") == Chunks{"Really?!", "Yes."});
    REQUIRE(brain::reply_chunks("Wait... okay.") == Chunks{"Wait...", "okay."});

    /* A terminator no blank follows is no sentence end: a decimal stays whole. */
    REQUIRE(brain::reply_chunks("It is 3.14, not more.") == Chunks{"It is 3.14, not more."});

    /* A closing quote is not looked past: a cut there would take the words after it from their own sentence, as in
       `"Really?" she asked.`, so the next boundary has the piece instead. */
    REQUIRE(brain::reply_chunks("He said \"Go.\" Then left.") == Chunks{"He said \"Go.\" Then left."});
}

TEST_CASE("brain: a blank line is a paragraph break and a single line break is not", "[brain][chunks]") {
    REQUIRE(brain::reply_chunks("First paragraph.\n\nSecond paragraph.") ==
            Chunks{"First paragraph.", "Second paragraph."});

    /* Without a terminator the blank line is the cut, and the rest of the line goes with it. */
    REQUIRE(brain::reply_chunks("First paragraph\n  \n\tSecond paragraph") ==
            Chunks{"First paragraph", "Second paragraph"});
    REQUIRE(brain::reply_chunks("One\r\n\r\nTwo") == Chunks{"One", "Two"});

    /* One line break keeps a paragraph together, the way a message is typed with shift-enter. */
    REQUIRE(brain::reply_chunks("Line one\nline two") == Chunks{"Line one\nline two"});
    REQUIRE(brain::reply_chunks("Buy:\n- milk\n- bread") == Chunks{"Buy:\n- milk\n- bread"});
}

/* Pins RULE-CONTENT-09's "at most 1,000 characters" ([DOMAIN_RULES § Content]). */
TEST_CASE("brain: a chunk holds at most 1000 characters", "[brain][chunks]") {
    STATIC_REQUIRE(brain::kReplyChunkMaxChars == 1000);
    REQUIRE(brain::reply_chunks(std::string(1000, 'a')) == Chunks{std::string(1000, 'a')});

    /* A run with no blank has no word to cut at: the ceiling is the cut, the last resort. */
    REQUIRE(brain::reply_chunks(std::string(1001, 'a')) == Chunks{std::string(1000, 'a'), std::string(1, 'a')});
    REQUIRE(brain::reply_chunks(std::string(2500, 'a')) ==
            Chunks{std::string(1000, 'a'), std::string(1000, 'a'), std::string(500, 'a')});
}

TEST_CASE("brain: a character is a code point, and a cut never splits one", "[brain][chunks]") {
    /* 1,000 Cyrillic letters are 2,000 bytes and one chunk: the ceiling counts characters, not bytes. */
    const std::string thousand = repeat(kZhe, 1000);
    REQUIRE(thousand.size() == 2000);
    REQUIRE(brain::reply_chunks(thousand) == Chunks{thousand});
    REQUIRE(brain::reply_chunks(thousand + "a") == Chunks{thousand, "a"});

    /* 999 letters and a two-byte one are exactly the ceiling: the cut after it falls between characters. */
    const std::string edge = std::string(999, 'a') + std::string(kZhe);
    REQUIRE(edge.size() == 1001);
    REQUIRE(brain::reply_chunks(edge + "b") == Chunks{edge, "b"});
}

/* Pins RULE-CONTENT-09's "never mid-word" — the sentence over the ceiling is cut where a word ends. */
TEST_CASE("brain: a long sentence is cut at its last blank before the ceiling, never mid-word", "[brain][chunks]") {
    const std::string a(600, 'a');
    const std::string b(600, 'b');
    REQUIRE(brain::reply_chunks(a + " " + b + ".") == Chunks{a, b + "."});

    /* A word that would cross the ceiling opens the next chunk whole, and the blanks at the cut belong to neither. */
    const std::string nine(997, 'a');
    REQUIRE(brain::reply_chunks(nine + " bb") == Chunks{nine + " bb"}); /* 1,000 exactly: it fits */
    REQUIRE(brain::reply_chunks(nine + "  bbb ccc") == Chunks{nine, "bbb ccc"});

    /* A list's line breaks are blanks too — counted in the ceiling and cut at like any other: 200 words and 199
       line breaks are 999 characters, and the 201st would be the 1,004th. */
    const Chunks list = brain::reply_chunks(repeat("word\n", 300));
    REQUIRE(list.size() == 2);
    REQUIRE(code_points(list.at(0)) == 999);
    REQUIRE(code_points(list.at(1)) == 499);
}

TEST_CASE("brain: a reply with no terminal punctuation is one chunk", "[brain][chunks]") {
    REQUIRE(brain::reply_chunks("just some words, no end") == Chunks{"just some words, no end"});
}

TEST_CASE("brain: an empty or blank reply gives no chunk", "[brain][chunks]") {
    REQUIRE(brain::reply_chunks("").empty());
    REQUIRE(brain::reply_chunks(" \n\t\r\n ").empty());

    /* The blanks around a reply go the way the ones at a cut do. */
    REQUIRE(brain::reply_chunks(" \n Hi. \n") == Chunks{"Hi."});
}

/* The prompt's incoming provenance is not an outgoing attachment: the reply may not carry the markers. */
TEST_CASE("brain: incoming provenance markers are stripped from a reply", "[brain][chunks]") {
    REQUIRE(brain::without_provenance_markers("Сейчас покажу.\n\n[photo]") == "Сейчас покажу.");
    REQUIRE(brain::without_provenance_markers("[Photo] caption") == "caption");
    REQUIRE(brain::without_provenance_markers("Вот [voice note] смотри.") == "Вот смотри.");
    REQUIRE(brain::without_provenance_markers("[voice note 42 s] [sticker] [video note]") == "");
    REQUIRE(brain::without_provenance_markers("[forwarded] [photo]") == "");
    REQUIRE(brain::without_provenance_markers("Вот [photo] смотри.") == "Вот смотри.");
    REQUIRE(brain::without_provenance_markers("обычный ответ") == "обычный ответ");
    REQUIRE(brain::without_provenance_markers("[photography] [photo_album]") == "[photography] [photo_album]");
}

/* Pins RULE-CONTENT-09's "no empty piece exists and the pieces together are the reply": on a reply that uses every
   rule,
   and on bytes that are not UTF-8, which pass through as they are — a stray continuation byte joins the character
   before it and a truncated sequence is one of its own — so nothing is lost. */
TEST_CASE("brain: joined, the chunks are the reply apart from the separator blanks", "[brain][chunks]") {
    const std::string ellipsis{kEllipsis};
    const std::string broken = "cd" + std::string("\x80\xE2\x80", 3);
    const std::string reply =
        "  First. Second! Third?\n\nFourth" + ellipsis + " fifth.\n" + repeat(kZhe, 700) + " sixth\n\n" + broken;
    const Chunks chunks = brain::reply_chunks(reply);
    REQUIRE(chunks ==
            Chunks{"First.", "Second!", "Third?", "Fourth" + ellipsis, "fifth.", repeat(kZhe, 700) + " sixth", broken});

    std::string joined;
    for (const auto& chunk : chunks) {
        REQUIRE_FALSE(chunk.empty());
        REQUIRE(code_points(chunk) <= 1000);
        /* No chunk carries the blanks a cut fell in. */
        REQUIRE(chunk.front() != ' ');
        REQUIRE(chunk.back() != ' ');
        REQUIRE(chunk.front() != '\n');
        REQUIRE(chunk.back() != '\n');
        joined += chunk;
    }
    REQUIRE(without_blanks(joined) == without_blanks(reply));
}

/* Pins RULE-CONTENT-09's forty: a sentence end is a cut only once the text after it has arrived, and the piece leaves
   only when it holds the minimum — the end of what was fed is never a cut, so a closing quote or a `…` the model has
   not written yet still joins its sentence. */
TEST_CASE("brain: a piece leaves once a sentence end is confirmed and forty characters are held",
          "[brain][chunks][RULE-CONTENT-09]") {
    STATIC_REQUIRE(brain::kReplyChunkMinChars == 40);
    brain::ReplyChunker chunks;
    const std::string first = "First sentence, long enough to leave on its own.";
    REQUIRE(code_points(first) >= 40);
    REQUIRE(chunks.feed(first));
    REQUIRE(chunks.take().empty()); /* its end is the end of what was fed */
    CHECK_FALSE(chunks.feed(" "));  /* only the first delta says so */
    REQUIRE(chunks.take().empty()); /* a blank alone confirms nothing yet */
    chunks.feed("Second");
    REQUIRE(chunks.take() == Chunks{first});
    REQUIRE(chunks.take().empty());             /* taken once */
    REQUIRE(chunks.rest() == Chunks{"Second"}); /* the end of a whole reply is a cut, under the minimum */
    REQUIRE(chunks.rest().empty());
}

/* Short sentences wait for the next one: one message per "Да." would read as a burst. */
TEST_CASE("brain: a sentence under forty characters waits for the next one", "[brain][chunks]") {
    brain::ReplyChunker chunks;
    const std::string sentence = "One two three.";
    REQUIRE(code_points(sentence) == 14);
    for (int index = 0; index < 3; ++index) {
        chunks.feed(sentence + " ");
        REQUIRE(chunks.take().empty()); /* nothing, then 14 and 29 characters confirmed: under the minimum */
    }
    /* 44: the third end is the first over the minimum, so the three sentences go as one piece. */
    chunks.feed(sentence + " ");
    REQUIRE(chunks.take() == Chunks{sentence + " " + sentence + " " + sentence});
    REQUIRE(chunks.take().empty());
    /* Whatever the reply ends with is the last piece, under the minimum. */
    REQUIRE(chunks.rest() == Chunks{sentence});

    brain::ReplyChunker short_reply;
    REQUIRE(short_reply.feed("Da. "));
    short_reply.feed("Net.");
    REQUIRE(short_reply.take().empty());
    REQUIRE(short_reply.rest() == Chunks{"Da. Net."});

    /* A blank-only reply cuts to nothing. */
    brain::ReplyChunker blank;
    REQUIRE(blank.feed("  \n "));
    REQUIRE(blank.take().empty());
    REQUIRE(blank.rest().empty());
}

/* The ceiling holds while the text streams: a sentence too long to wait for its end is cut as the planner cuts it,
   and the minimum never carries a piece past the ceiling. */
TEST_CASE("brain: the ceiling holds while a piece is still arriving", "[brain][chunks][RULE-CONTENT-09]") {
    brain::ReplyChunker chunks;
    const std::string a(600, 'a');
    const std::string b(600, 'b');
    REQUIRE(chunks.feed(a + " " + b));
    /* 1,200 characters with no sentence end: the last whole word before the ceiling is the cut, as for a whole
       reply, and the second word waits for what follows it. */
    REQUIRE(chunks.take() == Chunks{a});
    CHECK_FALSE(chunks.feed("."));
    REQUIRE(chunks.take().empty()); /* the sentence has not ended, and `b` may still grow */
    REQUIRE(chunks.rest() == Chunks{b + "."});

    /* A short sentence in front of a word too long for the ceiling beside it: the cut falls back before the word, so
       the piece is the short sentence alone and never a word cut in two. */
    brain::ReplyChunker front;
    const std::string word(1000, 'w');
    REQUIRE(front.feed("Da. " + word + " b"));
    REQUIRE(front.take() == Chunks{"Da.", word});
    REQUIRE(front.rest() == Chunks{"b"});
}
