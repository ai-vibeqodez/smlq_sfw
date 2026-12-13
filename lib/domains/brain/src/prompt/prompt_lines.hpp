/** @file prompt_lines.hpp speaker_line and mood_guidance — the fixed strings a prompt's style sections are made of
    and the one line that states who is speaking */

#ifndef BRAIN_SRC_PROMPT_PROMPT_LINES_HPP
#define BRAIN_SRC_PROMPT_PROMPT_LINES_HPP

/* The strings are code, not configuration: a section about tone, or about who is speaking, must read the same on every
   build, and a test pins each of them. Split from the builder for the 500-line ceiling, and because the fixed text is
   one responsibility apart from the budget arithmetic that pays it. */

#include "core/telemetry/labels.hpp"

#include <optional>
#include <string>

namespace aw::smlq_sfw::brain::detail {

/* Who is speaking, as one fixed line after the persona — always included, never the model's words: the husband's chat
   says so, and a contact's states the standing code derived (docs/MEMORY.md § Attitude, RULE-MEMORY-08). */
[[nodiscard]] std::string speaker_line(bool husband, core::AttitudeLabel standing);

/* Mood's section, priority 7: the label and exactly three fixed style lines. The header says what the section may not
   do, because a section about tone must never be read as a licence to change the answer. A neutral label is the
   baseline the approved profile already sounds like, and `error` is a metric status no chat is ever in, so both answer
   nothing. */
[[nodiscard]] std::optional<std::string> mood_guidance(core::MoodLabel label);

} // namespace aw::smlq_sfw::brain::detail

#endif // BRAIN_SRC_PROMPT_PROMPT_LINES_HPP
