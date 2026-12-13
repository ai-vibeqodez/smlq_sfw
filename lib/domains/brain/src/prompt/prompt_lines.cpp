/** @file prompt_lines.cpp speaker_line and mood_guidance: the fixed strings the prompt's style sections are made of */

#include "prompt_lines.hpp"

#include <fmt/format.h>

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::brain::detail {

namespace {

/* Mood's guidance as a label and exactly three instructions: the header and each line are the section's whole text. */
struct MoodGuidance {
    std::string_view label;
    std::array<std::string_view, 3> instructions;
};

constexpr MoodGuidance kSadGuidance{"грустное",
                                    {"Говори тише, мягче и короче.", "Не восклицай и не подбадривай через силу.",
                                     "Будь рядом, а не старайся развеселить."}};

constexpr MoodGuidance kHappyGuidance{
    "весёлое",
    {"Говори теплее и живее.", "Позволь себе больше эмоций и восклицаний.", "Фразы короче и легче, ритм бодрее."}};

} // namespace

std::string speaker_line(bool husband, core::AttitudeLabel standing) {
    if (husband) return "Кто говорит: твой муж.";
    std::string line{"Кто говорит: не муж. "};
    switch (standing) {
    case core::AttitudeLabel::stranger:
        line += "Он для тебя незнакомец: держи дистанцию, говори вежливо и коротко.";
        break;
    case core::AttitudeLabel::neutral:
        line += "Он не чужой, но и не близкий: говори тепло, но без близости.";
        break;
    case core::AttitudeLabel::friendly:
        line += "Он для тебя дружеский: говори теплее и свободнее.";
        break;
    case core::AttitudeLabel::close:
        line += "Он тебе близкий: говори как с родным человеком.";
        break;
    case core::AttitudeLabel::hostile:
        line += "Он для тебя враждебный: говори сухо и коротко, не подпускай.";
        break;
    }
    return line;
}

std::optional<std::string> mood_guidance(core::MoodLabel label) {
    const MoodGuidance* guidance = nullptr;
    if (label == core::MoodLabel::sad) guidance = &kSadGuidance;
    if (label == core::MoodLabel::happy) guidance = &kHappyGuidance;
    if (guidance == nullptr) return std::nullopt;
    auto text =
        fmt::format("Настроение: {}. Это только стиль — смысл, факты и просьбы собеседника важнее.\n", guidance->label);
    for (const auto& instruction : guidance->instructions)
        text += fmt::format("- {}\n", instruction);
    return text;
}

} // namespace aw::smlq_sfw::brain::detail
