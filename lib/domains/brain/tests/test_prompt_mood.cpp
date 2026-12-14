/** @file test_prompt_mood.cpp the mood guidance section: its label, its three fixed instructions, the style-only
    rule, the neutral label adding nothing, and the whole-section drop at priority 7 */

#include "brain/prompt_builder.hpp"
#include "core/channel/message.hpp"
#include "core/storage/memory_store.hpp"

#include "prompt/budget_prompt_builder.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;

namespace {

core::channel::IncomingMessage incoming(core::MessageId id, std::string text) {
    core::channel::IncomingMessage message;
    message.chat_id = 7;
    message.message_id = id;
    message.sender_user_id = 11;
    message.text = std::move(text);
    return message;
}

core::MemoryMessage stored(core::MessageId id, std::string text, core::MessageDirection direction) {
    core::MemoryMessage message;
    message.chat_id = 7;
    message.message_id = id;
    message.sender_user_id = direction == core::MessageDirection::outgoing ? 1 : 11;
    message.direction = direction;
    message.text = std::move(text);
    return message;
}

/* `bytes` ASCII bytes: an estimate of exactly ceil(bytes / 3) tokens. */
std::string text_of(std::size_t bytes, char fill = 'a') {
    const std::string text(bytes, fill);
    return text;
}

core::UserFact stored_fact(std::string key, std::string value) {
    core::UserFact fact;
    fact.chat_id = 7;
    fact.key = std::move(key);
    fact.value = std::move(value);
    fact.confidence = 0.9;
    return fact;
}

brain::PromptExcerpt hit(core::MessageId message_id, std::string text, core::MessageDirection direction,
                         std::int64_t unix_seconds, float score) {
    brain::PromptExcerpt value;
    value.score = score;
    auto message = stored(message_id, std::move(text), direction);
    message.created_at = core::Timestamp{std::chrono::seconds{unix_seconds}};
    value.messages.push_back(std::move(message));
    return value;
}

/* How many lines begin with `- `: the guidance section's bound is about whole instruction lines. */
std::size_t instruction_lines(std::string_view text) {
    std::size_t count = 0;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        if (line.starts_with("- ")) ++count;
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return count;
}

} // namespace

/* Mood's section, priority 7: the label and exactly three fixed lines, after the style examples and before the
   window. Style only — it may not carry a fact, an excerpt or an example, and it cannot replace the persona. */
TEST_CASE("brain: a sad mood adds one guidance section with three instructions", "[brain][prompt][mood]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "ты — одобренный голос";
    request.history.push_back(stored(20, "in the window", core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(hit(9, "older memory", core::MessageDirection::incoming, 1765100000, 0.8F));
    request.facts.push_back(stored_fact("occupation", "инженер"));
    request.style_examples.push_back({.text = "Пример раз.", .mood = {}});
    request.mood = core::MoodLabel::sad;

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 7); /* persona, recall, facts, style, mood, window, current */
    REQUIRE(result.messages.at(4).role == "system");
    const auto& section = result.messages.at(4).content;
    REQUIRE(section.starts_with("Настроение: грустное."));
    REQUIRE(instruction_lines(section) == 3);
    REQUIRE(section.contains("- Говори тише, мягче и короче.\n"));
    REQUIRE(section.contains("- Не восклицай и не подбадривай через силу.\n"));
    REQUIRE(section.contains("- Будь рядом, а не старайся развеселить.\n"));
    REQUIRE(section.contains("смысл, факты и просьбы собеседника важнее"));
    /* Style only: no fact, no excerpt, no example, no persona in it. */
    REQUIRE(!section.contains("инженер"));
    REQUIRE(!section.contains("older memory"));
    REQUIRE(!section.contains("Пример раз."));
    REQUIRE(!section.contains("одобренный голос"));
    REQUIRE(result.messages.at(5).content == "in the window");
    REQUIRE(result.messages.at(6).content == "now");
    REQUIRE_FALSE(result.record.mood_truncated);
}

/* The other tone, and its own three lines: the happy guidance is not the sad one with another header. */
TEST_CASE("brain: a happy mood has its own label and instructions", "[brain][prompt][mood]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));
    request.mood = core::MoodLabel::happy;

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 3); /* persona, mood, current */
    const auto& section = result.messages.at(1).content;
    REQUIRE(section.starts_with("Настроение: весёлое."));
    REQUIRE(instruction_lines(section) == 3);
    REQUIRE(section.contains("- Говори теплее и живее.\n"));
    REQUIRE(!section.contains("тише"));
    REQUIRE_FALSE(result.record.mood_truncated);
}

/* The baseline is the profile's own voice, so a neutral or never-set mood leaves the prompt exactly as it was before
   the section existed — and the record says nothing was cut. */
TEST_CASE("brain: a neutral or missing mood adds no guidance section", "[brain][prompt][mood]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "you are a companion";
    request.current.push_back(incoming(21, "now"));

    const auto neutral = builder.build(request);
    REQUIRE(neutral.messages.size() == 2);
    REQUIRE_FALSE(neutral.record.mood_truncated);
    REQUIRE(!neutral.messages.at(0).content.contains("Настроение:"));

    request.mood = core::MoodLabel::neutral;
    const auto explicit_neutral = builder.build(request);
    REQUIRE(explicit_neutral.messages.size() == 2);
    REQUIRE_FALSE(explicit_neutral.record.mood_truncated);
}

/* Priority 7, the last section filled: the window, Recall and the facts take the shared 4,392 first, so a prompt that
   spends it all has no room for the guidance at all — dropped whole, not shown as a header over nothing, and the cut
   is what the record says. */
TEST_CASE("brain: the mood section is dropped when the earlier sections spend the budget", "[brain][prompt][mood]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(2, text_of(3000, 'b'), core::MessageDirection::incoming));
    request.history.push_back(stored(1, text_of(3000, 'a'), core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(hit(9, text_of(3000, 'y'), core::MessageDirection::outgoing, 1765100000, 0.8F));
    request.excerpts.push_back(hit(8, text_of(3000, 'x'), core::MessageDirection::incoming, 1765000000, 0.9F));
    for (std::size_t index = 0; index < brain::PromptBudget::facts_limit; ++index) {
        request.facts.push_back(stored_fact(fmt::format("k{}", index), text_of(100, 'v')));
    }
    request.mood = core::MoodLabel::sad;

    const auto result = builder.build(request);
    REQUIRE(result.record.mood_truncated);
    for (const auto& message : result.messages) {
        REQUIRE(!message.content.starts_with("Настроение:"));
    }
}
