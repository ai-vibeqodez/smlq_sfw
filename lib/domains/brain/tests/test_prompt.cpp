/** @file test_prompt.cpp The budget table, the estimator, the window's whole-message cut, every section's cap and
    the burst's ordering */

#include "brain/personality.hpp"
#include "brain/prompt_builder.hpp"
#include "core/channel/message.hpp"
#include "core/storage/memory_store.hpp"

#include "prompt/budget_prompt_builder.hpp"
#include "prompt_fixture.hpp"
#include "prompt/request_prefix.hpp"
#include "prompt/token_budget.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace brain = aw::smlq_sfw::brain;
namespace core = aw::smlq_sfw::core;

using brain::testing::excerpt;
using brain::testing::incoming;
using brain::testing::stored;
using brain::testing::stored_fact;
using brain::testing::text_of;

/* The numbers in docs/MEMORY.md § Prompt budget and docs/LLM.md: the prose and the code move together. */
TEST_CASE("brain: the prompt budget is the documented one", "[brain][prompt]") {
    STATIC_REQUIRE(brain::PromptBudget::context_tokens == 8192);
    STATIC_REQUIRE(brain::PromptBudget::system_tokens == 1200);
    STATIC_REQUIRE(brain::PromptBudget::current_message_tokens == 800);
    STATIC_REQUIRE(brain::PromptBudget::task_instructions_tokens == 700);
    STATIC_REQUIRE(brain::PromptBudget::output_tokens == 1100);
    STATIC_REQUIRE(brain::PromptBudget::recent_context_tokens == 2000);
    STATIC_REQUIRE(brain::PromptBudget::recent_message_limit == 24);
    STATIC_REQUIRE(brain::PromptBudget::memory_excerpts_tokens == 2200);
    STATIC_REQUIRE(brain::PromptBudget::facts_tokens == 600);
    STATIC_REQUIRE(brain::PromptBudget::facts_limit == 20);
    STATIC_REQUIRE(brain::PromptBudget::personality_tokens == 800);
    STATIC_REQUIRE(brain::PromptBudget::mood_tokens == 300);
    STATIC_REQUIRE(brain::PromptBudget::optional_tokens == 4392);
}

TEST_CASE("brain: the token estimate over-counts rather than under-counts", "[brain][prompt]") {
    REQUIRE(brain::detail::estimate_tokens("") == 0);
    REQUIRE(brain::detail::estimate_tokens("a") == 1);
    REQUIRE(brain::detail::estimate_tokens("abc") == 1);
    REQUIRE(brain::detail::estimate_tokens("abcd") == 2);
    REQUIRE(brain::detail::estimate_tokens(text_of(2400)) == 800);
}

TEST_CASE("brain: the prompt is the system text, the stored window and the current message", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "you are a companion";
    /* The store returns newest first; the builder reverses into chronological turns. */
    request.history.push_back(stored(11, "her earlier reply", core::MessageDirection::outgoing));
    request.history.push_back(stored(10, "his earlier question", core::MessageDirection::incoming));
    request.current.push_back(incoming(5, "hello"));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 4);
    REQUIRE(result.messages.at(0).role == "system");
    /* The persona, then the one line that says who is speaking: the system text is what it was plus that line. */
    REQUIRE(result.messages.at(0).content.starts_with("you are a companion\n\nКто говорит: "));
    REQUIRE(result.messages.at(1).role == "user");
    REQUIRE(result.messages.at(1).content == "his earlier question");
    REQUIRE(result.messages.at(2).role == "assistant");
    REQUIRE(result.messages.at(2).content == "her earlier reply");
    REQUIRE(result.messages.at(3).role == "user");
    REQUIRE(result.messages.at(3).content == "hello");
    REQUIRE(result.record.selected_message_ids == std::vector<core::MessageId>{10, 11, 5});
    REQUIRE_FALSE(result.record.recent_truncated);
    REQUIRE_FALSE(result.record.current_truncated);
    REQUIRE_FALSE(result.record.system_truncated);
}

/* A turn with nothing to answer — a proactive one — is told what to do instead: the instruction is the prompt's last
   message, the stored window is still the context, and it is the one tail no stored message id names. */
TEST_CASE("brain: a turn with nothing to answer ends with its instruction", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "you are a companion";
    request.history.push_back(stored(11, "her earlier reply", core::MessageDirection::outgoing));
    request.instruction = "write first";

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 3); /* persona, the window, the instruction */
    REQUIRE(result.messages.at(1).role == "assistant");
    REQUIRE(result.messages.at(1).content == "her earlier reply");
    REQUIRE(result.messages.at(2).role == "user");
    REQUIRE(result.messages.at(2).content == "write first");
    REQUIRE(result.record.selected_message_ids == std::vector<core::MessageId>{11});
    REQUIRE_FALSE(result.record.current_truncated);

    /* Paid from the task-instruction slot, not the current-message one: 700 tokens is its cap, and past it the tail is
       what is kept. */
    request.instruction = text_of(2100);
    REQUIRE_FALSE(builder.build(request).record.current_truncated);
    request.instruction = text_of(3000);
    const auto cut = builder.build(request);
    REQUIRE(cut.record.current_truncated);
    REQUIRE(cut.messages.back().content == text_of(2100));
}

/* A request with neither a burst nor an instruction is the misuse the guard refuses: the persona alone, never a read
   past the end of an empty burst. */
TEST_CASE("brain: a request with nothing to answer is the persona alone", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "you are a companion";
    request.history.push_back(stored(11, "her earlier reply", core::MessageDirection::outgoing));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 1);
    REQUIRE(result.messages.at(0).role == "system");
    REQUIRE(result.record.selected_message_ids.empty());
}

/* Recall's section, priority 3: one system message after the persona, the hits in chronological order with their
   provenance, a hit already in the window or the burst skipped, and the record carrying ids, scores and the model. */
TEST_CASE("brain: the excerpt section is chronological, capped and recorded", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(20, "in the window", core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpt_model = "nomic-embed-test";
    request.excerpts.push_back(excerpt(9, "newer memory", core::MessageDirection::outgoing, 1765100000, 0.8F));
    request.excerpts.push_back(excerpt(8, "older memory", core::MessageDirection::incoming, 1765000000, 0.9F));
    /* Both are already in the prompt, so neither is repeated in the section. */
    request.excerpts.push_back(excerpt(20, "in the window", core::MessageDirection::incoming, 1765000000, 0.7F));
    request.excerpts.push_back(excerpt(21, "now", core::MessageDirection::incoming, 1765100000, 0.7F));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 4); /* persona, excerpt section, window, current */
    REQUIRE(result.messages.at(1).role == "system");
    const auto& section = result.messages.at(1).content;
    REQUIRE(section.starts_with("Ранее в этом разговоре:"));
    /* Chronological, oldest first: the store ranks by score, the prompt reads as a conversation. */
    REQUIRE(section.contains("- [2025-12-06] user: older memory"));
    REQUIRE(section.contains("- [2025-12-07] assistant: newer memory"));
    REQUIRE(section.find("older memory") < section.find("newer memory"));
    REQUIRE(result.record.excerpt_frames_included == 2);
    REQUIRE(result.record.excerpt_message_ids == std::vector<core::MessageId>{8, 9});
    REQUIRE(result.record.excerpt_scores == std::vector<float>{0.9F, 0.8F});
    REQUIRE(result.record.excerpt_model == "nomic-embed-test");
    REQUIRE_FALSE(result.record.excerpts_truncated);
    REQUIRE(result.record.estimated_tokens > 0);
}

/* The section is capped at 2,200 tokens and selects whole frames by anchor score: the best two fit and the
   lowest-scored is dropped whole, recorded as the cut. */
TEST_CASE("brain: the excerpt section is capped by anchor score and whole frames", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(excerpt(1, text_of(2400, 'a'), core::MessageDirection::incoming, 1000, 0.9F));
    request.excerpts.push_back(excerpt(2, text_of(2400, 'b'), core::MessageDirection::incoming, 2000, 0.8F));
    request.excerpts.push_back(excerpt(3, text_of(2400, 'c'), core::MessageDirection::incoming, 3000, 0.7F));

    const auto result = builder.build(request);
    REQUIRE(result.record.excerpts_truncated);
    REQUIRE(result.record.excerpt_message_ids == std::vector<core::MessageId>{1, 2});
    REQUIRE(result.messages.at(1).content.contains(text_of(2400, 'a')));
    REQUIRE(result.messages.at(1).content.contains(text_of(2400, 'b')));
    REQUIRE(!result.messages.at(1).content.contains(text_of(2400, 'c')));
    REQUIRE(brain::detail::estimate_tokens(result.messages.at(1).content) <=
            brain::PromptBudget::memory_excerpts_tokens);
}

/* Two windows that share a turn are one recalled dialogue: the overlap is not repeated, the frame takes its best
   anchor's score, and the lines are chronological user/assistant turns. */
TEST_CASE("brain: overlapping recall frames merge into one dialogue", "[brain][prompt][RULE-MEMORY-05]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));
    const auto turn = [](core::MessageId id, std::string text, core::MessageDirection direction, std::int64_t seconds) {
        auto message = stored(id, std::move(text), direction);
        message.created_at = core::Timestamp{std::chrono::seconds{seconds}};
        return message;
    };
    brain::PromptExcerpt first;
    first.score = 0.7F;
    first.messages.push_back(turn(8, "earlier question", core::MessageDirection::incoming, 1765000000));
    first.messages.push_back(turn(9, "middle answer", core::MessageDirection::outgoing, 1765000001));
    brain::PromptExcerpt second;
    second.score = 0.9F;
    second.messages.push_back(turn(9, "middle answer", core::MessageDirection::outgoing, 1765000001));
    second.messages.push_back(turn(10, "later follow-up", core::MessageDirection::incoming, 1765000002));
    request.excerpts.push_back(first);
    request.excerpts.push_back(second);

    const auto result = builder.build(request);
    REQUIRE(result.record.excerpt_frames_included == 1);
    REQUIRE(result.record.excerpt_message_ids == std::vector<core::MessageId>{8, 9, 10});
    REQUIRE(result.record.excerpt_scores == std::vector<float>{0.9F});
    REQUIRE(result.messages.at(1).content == "Ранее в этом разговоре:\n"
                                             "- [2025-12-06] user: earlier question\n"
                                             "- [2025-12-06] assistant: middle answer\n"
                                             "- [2025-12-06] user: later follow-up\n");
}

/* The window is cut by whole messages, oldest first, at its own 2,000-token ceiling: the two newest fit, the third
   would cross it and is dropped whole — never half a message. */
TEST_CASE("brain: the stored window is cut oldest-first by whole messages and the cut is recorded",
          "[brain][prompt][E2E-MEMORY-08]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(3, text_of(2400, 'c'), core::MessageDirection::outgoing));
    request.history.push_back(stored(2, text_of(2400, 'b'), core::MessageDirection::incoming));
    request.history.push_back(stored(1, text_of(2400, 'a'), core::MessageDirection::incoming));
    request.current.push_back(incoming(4, "now"));

    const auto result = builder.build(request);
    REQUIRE(result.record.recent_truncated);
    REQUIRE(result.record.selected_message_ids == std::vector<core::MessageId>{2, 3, 4});
    REQUIRE(result.messages.size() == 4); /* system + the two that fit + current */
    REQUIRE(result.messages.at(1).content == text_of(2400, 'b'));
    REQUIRE(result.messages.at(2).content == text_of(2400, 'c'));
    REQUIRE(result.messages.at(3).content == "now");
}

/* A burst is one reply: the last message is the current one and the earlier ones are context, in order, once. */
TEST_CASE("brain: the burst's earlier messages are context and its last is current", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(1, "one"));
    request.current.push_back(incoming(2, "two"));
    request.current.push_back(incoming(3, "three"));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 4);
    REQUIRE(result.messages.at(1).content == "one");
    REQUIRE(result.messages.at(2).content == "two");
    REQUIRE(result.messages.at(3).content == "three");
    REQUIRE(result.record.selected_message_ids == std::vector<core::MessageId>{1, 2, 3});
}

/* The writer stores a burst as it arrives, so the window can already hold the messages the handler is answering:
   they are context from the burst, never twice in the prompt. */
TEST_CASE("brain: a burst already stored is not duplicated from the window", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(3, "three", core::MessageDirection::incoming));
    request.history.push_back(stored(2, "two", core::MessageDirection::incoming));
    request.current.push_back(incoming(2, "two"));
    request.current.push_back(incoming(3, "three"));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 3);
    REQUIRE(result.messages.at(1).content == "two");
    REQUIRE(result.messages.at(2).content == "three");
}

TEST_CASE("brain: the fixed sections are cut at their caps and the cut is recorded", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = text_of(3603);                      /* 1,201 tokens at the estimate */
    request.current.push_back(incoming(1, text_of(2403, 'z'))); /* 801 tokens */

    const auto result = builder.build(request);
    REQUIRE(result.record.system_truncated);
    REQUIRE(result.record.current_truncated);
    /* The persona is cut at its cap; the speaker line is appended after it and never cut. */
    REQUIRE(result.messages.at(0).content.starts_with(text_of(3600)));
    REQUIRE(result.messages.at(0).content.size() > 3600);
    /* The current message keeps its tail (the ask), not its head. */
    REQUIRE(result.messages.at(1).content.size() == 2400);
    REQUIRE(result.messages.at(1).content == text_of(2400, 'z'));
}

/* Facts, priority 4: one system message after the persona and the recall section, one `key: value` line per fact, in
   the store's order — newest updated first. The record says how many reached the prompt. */
TEST_CASE("brain: the prompt carries the known facts as one system section", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(20, "in the window", core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(excerpt(9, "older memory", core::MessageDirection::incoming, 1765100000, 0.8F));
    request.facts.push_back(stored_fact("favourite_drink", "зелёный чай"));
    request.facts.push_back(stored_fact("occupation", "инженер"));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 5); /* persona, recall, facts, window, current */
    REQUIRE(result.messages.at(0).content.starts_with("s\n\nКто говорит: "));
    REQUIRE(result.messages.at(1).content.starts_with("Ранее в этом разговоре:"));
    REQUIRE(result.messages.at(2).role == "system");
    const auto& section = result.messages.at(2).content;
    REQUIRE(section.starts_with("Что я знаю о собеседнике:"));
    REQUIRE(section.contains("- favourite_drink: зелёный чай\n"));
    REQUIRE(section.contains("- occupation: инженер\n"));
    /* The store's order is kept: it is the newest-updated fact first, not an alphabet the builder invented. */
    REQUIRE(section.find("favourite_drink") < section.find("occupation"));
    REQUIRE(result.record.facts_included == 2);
    REQUIRE_FALSE(result.record.facts_truncated);
    REQUIRE(result.messages.at(3).content == "in the window");
    REQUIRE(result.messages.at(4).content == "now");
}

/* The section's cap: 600 tokens. Every fact is a whole line — the ninth of twenty does not fit and the rest are
   dropped, recorded as a cut rather than cut mid-value. 200-byte values are 69 tokens at the estimate, so 8 lines
   (552) fit under the cap and the 9th (636) would not. */
TEST_CASE("brain: the facts section is capped at 600 tokens and the rest are dropped whole", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));
    for (std::size_t index = 0; index < brain::PromptBudget::facts_limit; ++index) {
        request.facts.push_back(stored_fact(fmt::format("k{}", index), text_of(200, static_cast<char>('a' + index))));
    }

    const auto result = builder.build(request);
    REQUIRE(result.record.facts_truncated);
    REQUIRE(result.record.facts_included == 8);
    const auto& section = result.messages.at(1).content;
    REQUIRE(brain::detail::estimate_tokens(section) <= brain::PromptBudget::facts_tokens);
    for (std::size_t index = 0; index < result.record.facts_included; ++index) {
        REQUIRE(section.contains(fmt::format("- k{}: {}\n", index, text_of(200, static_cast<char>('a' + index)))));
    }
    /* The first fact that did not fit is absent whole, not a truncated line. */
    REQUIRE(!section.contains(fmt::format("- k{}: ", result.record.facts_included)));
}

/* Priority 4: the window and Recall's section are filled first, so what is left of the shared 4,392 is what the facts
   get. The window takes its full 2,000 and the rendered frames 2,030, leaving 362 of the facts' own 600 — nine lines
   of 36 tokens rather than the sixteen the full cap would hold. A later phase fills up the budget the same way. */
TEST_CASE("brain: the facts section is filled after the window and the excerpts", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(2, text_of(3000, 'b'), core::MessageDirection::incoming));
    request.history.push_back(stored(1, text_of(3000, 'a'), core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(excerpt(9, text_of(3000, 'y'), core::MessageDirection::outgoing, 1765100000, 0.8F));
    request.excerpts.push_back(excerpt(8, text_of(3000, 'x'), core::MessageDirection::incoming, 1765000000, 0.9F));
    for (std::size_t index = 0; index < brain::PromptBudget::facts_limit; ++index) {
        request.facts.push_back(stored_fact(fmt::format("k{}", index), text_of(100, 'v')));
    }

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 6); /* persona, excerpts, facts, the two window turns, current */
    REQUIRE(result.record.facts_truncated);
    REQUIRE(result.record.facts_included == 9);
    REQUIRE(brain::detail::estimate_tokens(result.messages.at(2).content) <= brain::PromptBudget::facts_tokens);
}

/* Nothing known yet is the ordinary case: no empty header over no facts. */
TEST_CASE("brain: a chat with no facts gets no facts section", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 2);
    REQUIRE(result.record.facts_included == 0);
    REQUIRE_FALSE(result.record.facts_truncated);
}

/* Personality's section, priority 6: the approved persona is the first system message — it replaced llm.system_prompt —
   and the examples follow the facts as one section, in approval order. */
TEST_CASE("brain: the approved profile's persona and examples are the prompt's style section", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "ты — одобренный голос";
    request.history.push_back(stored(20, "in the window", core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(excerpt(9, "older memory", core::MessageDirection::incoming, 1765100000, 0.8F));
    request.facts.push_back(stored_fact("occupation", "инженер"));
    request.style_examples.push_back({.text = "Пример раз.", .mood = {}});
    request.style_examples.push_back({.text = "Пример два.", .mood = {}});

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 6); /* persona, recall, facts, personality, window, current */
    REQUIRE(result.messages.at(0).content.starts_with("ты — одобренный голос\n\n"));
    REQUIRE(result.messages.at(3).role == "system");
    const auto& section = result.messages.at(3).content;
    REQUIRE(section.starts_with("Так я пишу:"));
    REQUIRE(section.contains("- Пример раз.\n"));
    REQUIRE(section.contains("- Пример два.\n"));
    /* Style only: the persona and the examples, never a fact, an excerpt or a tool result. */
    REQUIRE(!section.contains("инженер"));
    REQUIRE(!section.contains("older memory"));
    REQUIRE(result.record.style_examples_included == 2);
    REQUIRE_FALSE(result.record.style_examples_truncated);
    REQUIRE(result.messages.at(4).content == "in the window");
    REQUIRE(result.messages.at(5).content == "now");
}

/* No approved profile is the ordinary first run: llm.system_prompt is the persona and no section is added, so the
   prompt is exactly what it was before the profile existed. */
TEST_CASE("brain: no approved profile leaves the persona and adds no section", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "you are a companion";
    request.current.push_back(incoming(21, "now"));

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 2);
    REQUIRE(result.messages.at(0).content.starts_with("you are a companion\n\nКто говорит: "));
    REQUIRE(result.record.style_examples_included == 0);
    REQUIRE_FALSE(result.record.style_examples_truncated);
}

/* At most five examples, however many the profile carries: the sixth is a cut, and the five that fit are whole
   lines. */
TEST_CASE("brain: the personality section carries at most five examples", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));
    for (std::size_t index = 0; index < brain::kMaxStyleExamples + 1; ++index) {
        request.style_examples.push_back({.text = fmt::format("example {}", index), .mood = {}});
    }

    const auto result = builder.build(request);
    REQUIRE(result.record.style_examples_included == brain::kMaxStyleExamples);
    REQUIRE(result.record.style_examples_truncated);
    const auto& section = result.messages.at(1).content;
    REQUIRE(section.contains("- example 4\n"));
    REQUIRE(!section.contains("- example 5"));
}

/* The section's own cap: 800 tokens, its header paid first. A 600-byte example is 201 tokens as a line, so three fit
   (7 + 3 * 201 = 610) and the fourth would cross the cap: it is dropped whole, never cut mid-example. */
TEST_CASE("brain: the personality section is capped at 800 tokens and the rest are dropped whole", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.current.push_back(incoming(21, "now"));
    for (std::size_t index = 0; index < brain::kMaxStyleExamples; ++index) {
        request.style_examples.push_back({.text = text_of(600, static_cast<char>('a' + index)), .mood = {}});
    }

    const auto result = builder.build(request);
    REQUIRE(result.record.style_examples_included == 3);
    REQUIRE(result.record.style_examples_truncated);
    const auto& section = result.messages.at(1).content;
    REQUIRE(brain::detail::estimate_tokens(section) <= brain::PromptBudget::personality_tokens);
    for (std::size_t index = 0; index < result.record.style_examples_included; ++index) {
        REQUIRE(section.contains(text_of(600, static_cast<char>('a' + index))));
    }
    /* The first example that did not fit is absent whole, not a truncated line. */
    REQUIRE(!section.contains(text_of(600, 'd')));
}

/* Priority 6: the window, Recall and the facts take the shared 4,392 first, so the prompt that spends it all has no
   room for an example — the section is dropped whole, not shown as a header over nothing. */
TEST_CASE("brain: the personality section is dropped when the earlier sections spend the budget", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "s";
    request.history.push_back(stored(2, text_of(3000, 'b'), core::MessageDirection::incoming));
    request.history.push_back(stored(1, text_of(3000, 'a'), core::MessageDirection::incoming));
    request.current.push_back(incoming(21, "now"));
    request.excerpts.push_back(excerpt(9, text_of(3000, 'y'), core::MessageDirection::outgoing, 1765100000, 0.8F));
    request.excerpts.push_back(excerpt(8, text_of(3000, 'x'), core::MessageDirection::incoming, 1765000000, 0.9F));
    for (std::size_t index = 0; index < brain::PromptBudget::facts_limit; ++index) {
        request.facts.push_back(stored_fact(fmt::format("k{}", index), text_of(100, 'v')));
    }
    request.style_examples.push_back({.text = text_of(300), .mood = {}});

    const auto result = builder.build(request);
    REQUIRE(result.messages.size() == 6); /* persona, excerpts, facts, the two window turns, current */
    REQUIRE(result.record.style_examples_included == 0);
    REQUIRE(result.record.style_examples_truncated);
    for (const auto& message : result.messages) {
        REQUIRE(!message.content.starts_with("Так я пишу:"));
    }
}
TEST_CASE("brain: the static prefix is byte-stable", "[brain][prompt]") {
    brain::BudgetPromptBuilder builder;
    brain::PromptRequest request;
    request.system_prompt = "persona";
    request.current.push_back(incoming(1, "one"));
    request.mood = core::MoodLabel::sad;
    request.facts.push_back(stored_fact("k", "v"));
    const auto first = builder.build(request).messages.front().content;
    request.mood = core::MoodLabel::happy;
    request.facts.clear();
    request.excerpts.push_back(excerpt(2, "old", core::MessageDirection::incoming, 1000, 0.5F));
    REQUIRE(first == builder.build(request).messages.front().content);
    REQUIRE(first.starts_with(brain::detail::prompt_prefix("persona")));
    REQUIRE(brain::detail::prompt_prefix("persona") != brain::detail::prompt_prefix("reloaded"));
    const auto call = brain::detail::prefixed_side_call("persona", "schema");
    REQUIRE(call.front().content == brain::detail::prompt_prefix("persona"));
    REQUIRE(call.at(1).content == "schema");
}
