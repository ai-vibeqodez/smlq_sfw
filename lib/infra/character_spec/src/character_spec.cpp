/** @file character_spec.cpp CharacterSpec: the text's `##` sections read from their `Index:` lines, and the brief
    assembled from the core and the scene modules a request's wording touches */

#include "character_spec.hpp"

#include "character_spec/character_spec.hpp"
#include "character_spec/character_spec_text.hpp"

#include "telemetry/logger.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::character_spec {

namespace {

namespace tel = aw::smlq_sfw::telemetry;

/* The grammar of the text, as tools/ComfyUI/character_spec.md states it in its own first lines: a `# ` title, `## `
   sections, and in each one `* **Index:** core` or `* **Index:** scene · tags: a, b`. */
constexpr std::string_view kTitleMark = "# ";
constexpr std::string_view kHeadingMark = "## ";
constexpr std::string_view kIndexMark = "* **Index:**";
constexpr std::string_view kCore = "core";
constexpr std::string_view kScene = "scene";
/* The U+00B7 between a `scene` role and its tags, spelled in UTF-8 bytes: a compiler whose execution character set is
   not UTF-8 would re-encode a literal. */
constexpr std::string_view kSceneSeparator = "\xc2\xb7";
constexpr std::string_view kTagsMark = "tags:";
/* The byte order mark some Windows editors write in front of a UTF-8 file. */
constexpr std::string_view kBom = "\xef\xbb\xbf";

std::string_view trim(std::string_view text) {
    constexpr std::string_view blanks = " \t\r\n";
    const auto begin = text.find_first_not_of(blanks);
    if (begin == std::string_view::npos) return {};
    const auto end = text.find_last_not_of(blanks);
    return text.substr(begin, end - begin + 1);
}

/* The prompt budget's own arithmetic (brain's estimate_tokens, which this layer cannot reach): one token per three
   UTF-8 bytes, rounded up, so the estimate errs towards leaving a module out rather than letting one in. */
std::size_t estimate_tokens(std::string_view text) noexcept {
    return (text.size() + 2) / 3;
}

/* `text` lowercased for a match that ignores case. The tags and the wording are Russian, so std::tolower is not
   enough: the Cyrillic block U+0400..U+044F is folded byte by byte, as UTF-8 lays it out. Its uppercase half is
   D0 80..D0 AF in one run, and its lowercase is two: U+0430..U+043F (D0 B0..D0 BF) under the same lead byte, then
   U+0440..U+044F (D1 80..D1 8F) under the next one. A byte that begins no uppercase pair is copied. */
std::string lowercase(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size(); ++at) {
        const auto byte = static_cast<unsigned char>(text.at(at));
        const auto next = at + 1 < text.size() ? static_cast<unsigned char>(text.at(at + 1)) : 0U;
        if (byte == 0xD0 && next >= 0x80 && next <= 0x8F) {
            /* U+0400..U+040F, Ё among them. */
            out.push_back(static_cast<char>(0xD1));
            out.push_back(static_cast<char>(next + 0x10));
            ++at;
        } else if (byte == 0xD0 && next >= 0x90 && next <= 0x9F) {
            /* U+0410..U+041F, А to П. */
            out.push_back(text.at(at));
            out.push_back(static_cast<char>(next + 0x20));
            ++at;
        } else if (byte == 0xD0 && next >= 0xA0 && next <= 0xAF) {
            /* U+0420..U+042F, Р to Я. */
            out.push_back(static_cast<char>(0xD1));
            out.push_back(static_cast<char>(next - 0x20));
            ++at;
        } else if (byte >= static_cast<unsigned char>('A') && byte <= static_cast<unsigned char>('Z')) {
            out.push_back(static_cast<char>(byte + 0x20));
        } else {
            out.push_back(text.at(at));
        }
    }
    return out;
}

/* Reads what follows the Index mark: `core`, or `scene · tags: a, b`. Empty when the line is one of the two, and why
   it is neither when it is not. `section` is filled only as far as the line was well-formed. */
std::string read_role(std::string_view rest, Section& section) {
    const auto separator = rest.find(kSceneSeparator);
    const bool tagged = separator != std::string_view::npos;
    const auto role = trim(rest.substr(0, separator));
    if (role == kCore && !tagged) {
        section.core = true;
        return {};
    }
    if (role != kScene || !tagged) return "is neither `core` nor `scene` with a `tags:` list";
    const auto list = trim(rest.substr(separator + kSceneSeparator.size()));
    if (!list.starts_with(kTagsMark)) return "names no `tags:` list";
    auto tags = list.substr(kTagsMark.size());
    while (true) {
        const auto comma = tags.find(',');
        const auto tag = lowercase(trim(tags.substr(0, comma)));
        if (!tag.empty()) section.tags.push_back(tag);
        if (comma == std::string_view::npos) break;
        tags = tags.substr(comma + 1);
    }
    if (section.tags.empty()) return "carries no tag";
    return {};
}

/* The lines under a heading, joined with a newline and without the blank ones at either end. */
std::string prose(const std::vector<std::string_view>& lines) {
    std::size_t first = 0;
    std::size_t last = lines.size();
    while (first < last && trim(lines.at(first)).empty())
        ++first;
    while (last > first && trim(lines.at(last - 1)).empty())
        --last;
    std::string out;
    for (std::size_t at = first; at < last; ++at) {
        if (at > first) out.push_back('\n');
        out.append(lines.at(at));
    }
    return out;
}

struct Parsed {
    std::string title;
    std::vector<Section> sections;
    /* The first problem found, and empty when there was none. */
    std::string error;
};

/* The text, section by section. Everything before the first `##` heading is dropped but the `# ` title: the shipped
   file opens with a comment addressed to whoever edits it, which is no part of a prompt. A section is read into
   `sections.back().text` as its heading, and its lines are appended once the section closes. */
Parsed parse(std::string_view text) {
    Parsed parsed;
    if (text.starts_with(kBom)) text.remove_prefix(kBom.size());
    std::vector<std::string_view> body;
    bool index_seen = false;

    /* Ends the open section: its prose goes under its heading, or the missing Index line undoes the whole read. */
    const auto close = [&] {
        if (parsed.sections.empty()) return;
        auto& section = parsed.sections.back();
        if (!index_seen) {
            parsed.error = fmt::format("section \"{}\" carries no Index line", section.text);
            parsed.sections.clear();
            return;
        }
        if (const auto lines = prose(body); !lines.empty()) section.text += fmt::format("\n{}", lines);
        body.clear();
    };

    for (std::size_t at = 0; at < text.size();) {
        auto end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        auto line = text.substr(at, end - at);
        at = end + 1;
        if (line.ends_with('\r')) line.remove_suffix(1);

        if (line.starts_with(kHeadingMark)) {
            close();
            if (!parsed.error.empty()) return parsed;
            parsed.sections.push_back(Section{.text = std::string{line}, .core = false, .tags = {}});
            index_seen = false;
        } else if (line.starts_with(kTitleMark) && parsed.sections.empty() && parsed.title.empty()) {
            parsed.title = line;
        } else if (!parsed.sections.empty()) {
            const auto trimmed = trim(line);
            const auto& heading = parsed.sections.back().text;
            if (!trimmed.starts_with(kIndexMark)) {
                body.push_back(line);
            } else if (index_seen) {
                parsed.error = fmt::format("section \"{}\" carries two Index lines", heading);
                parsed.sections.clear();
                return parsed;
            } else {
                index_seen = true;
                if (auto problem = read_role(trimmed.substr(kIndexMark.size()), parsed.sections.back());
                    !problem.empty()) {
                    parsed.error = fmt::format("section \"{}\": its Index line {}", heading, problem);
                    parsed.sections.clear();
                    return parsed;
                }
            }
        }
    }
    close();
    if (parsed.error.empty() && parsed.sections.empty()) parsed.error = "the text carries no `## ` section heading";
    return parsed;
}

/* The brief: the title, then each selected section, a blank line between two blocks. */
std::string join(const std::string& title, const std::vector<Section>& sections, const std::vector<bool>& selected) {
    std::string out;
    const auto append = [&out](std::string_view block) {
        if (!out.empty()) out.append("\n\n");
        out.append(block);
    };
    if (!title.empty()) append(title);
    for (std::size_t at = 0; at < sections.size(); ++at) {
        if (selected.at(at)) append(sections.at(at).text);
    }
    return out;
}

std::size_t count(const std::vector<Section>& sections, bool core) {
    return static_cast<std::size_t>(std::ranges::count(sections, core, &Section::core));
}

} // namespace

CharacterSpec::CharacterSpec(std::string text)
    : text_(std::move(text)) {
    auto parsed = parse(text_);
    if (!parsed.error.empty()) {
        tel::Warn("character_spec: cannot read the character spec: {} — every brief is the whole text", parsed.error);
        return;
    }
    title_ = std::move(parsed.title);
    sections_ = std::move(parsed.sections);

    std::vector<bool> core_only(sections_.size(), false);
    for (std::size_t at = 0; at < sections_.size(); ++at)
        core_only.at(at) = sections_.at(at).core;
    const auto tokens = estimate_tokens(join(title_, sections_, core_only));
    if (tokens > core::kCharacterSpecTokens) {
        tel::Warn("character_spec: the identity core alone is {} tokens, over the cap of {} — no brief of this text "
                  "fits it",
                  tokens, core::kCharacterSpecTokens);
    }
    tel::Debug("character_spec: read {} sections, {} of them core, {} tokens in the core", sections_.size(),
               count(sections_, true), tokens);
}

std::string CharacterSpec::assemble(std::string_view scene) const {
    if (sections_.empty()) return text_;

    /* In file order: the core always, and a scene section when one of its tags is in the wording. */
    const auto wording = lowercase(scene);
    const auto core_sections = count(sections_, true);
    std::vector<bool> selected(sections_.size(), false);
    std::size_t matched = 0;
    for (std::size_t at = 0; at < sections_.size(); ++at) {
        const auto& section = sections_.at(at);
        if (section.core) {
            selected.at(at) = true;
        } else if (std::ranges::any_of(section.tags, [&](const std::string& tag) { return wording.contains(tag); })) {
            selected.at(at) = true;
            ++matched;
        }
    }
    /* No tag matched: which modules the scene needs is not known, so none is left out. */
    const bool fail_open = matched == 0;
    if (fail_open) selected.assign(sections_.size(), true);
    auto scene_sections = static_cast<std::size_t>(std::ranges::count(selected, true)) - core_sections;

    /* Over the cap, a scene module goes — the last in the file first, so the first-listed ones stay the longest — and
       a core one never does: the core alone may exceed the cap, and still names the face. */
    std::size_t dropped = 0;
    auto brief = join(title_, sections_, selected);
    while (estimate_tokens(brief) > core::kCharacterSpecTokens) {
        auto last = selected.size();
        while (last > 0 && (!selected.at(last - 1) || sections_.at(last - 1).core))
            --last;
        if (last == 0) break;
        selected.at(last - 1) = false;
        ++dropped;
        --scene_sections;
        brief = join(title_, sections_, selected);
    }

    tel::Debug("character_spec: brief assembled: core={} scene={} dropped={} fail_open={} tokens={}", core_sections,
               scene_sections, dropped, fail_open, estimate_tokens(brief));
    return brief;
}

std::shared_ptr<core::ICharacterSpec> create_character_spec() {
    return std::make_shared<CharacterSpec>(std::string{kCharacterSpecText});
}

} // namespace aw::smlq_sfw::infra::character_spec
