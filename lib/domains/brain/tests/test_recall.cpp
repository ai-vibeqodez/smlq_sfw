/** @file test_recall.cpp the recall path: the query text, the excerpt section, the dialogue windows and the gate */

#include "llm_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/spdlog.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace btesting = aw::smlq_sfw::brain::testing;
using btesting::event;
using btesting::ping;
using btesting::Rig;
using btesting::stored;

namespace aw::smlq_sfw::brain {

/* The query is what the semantic search embeds: the last three turns of the conversation, the burst included, in
   chronological order. A follow-up question therefore recalls what it follows, not only the message alone. */
TEST_CASE("brain: the recall query is the last three context messages", "[brain][llm]") {
    Rig r;
    r.memory->history.push_back(stored(2, "how was the day", core::MessageDirection::incoming));
    r.memory->history.push_back(stored(1, "we talked about the car", core::MessageDirection::incoming));
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->embed_calls.load() == 1);
    REQUIRE(r.llm->embedded.size() == 1);
    REQUIRE(r.llm->embedded.front() == "we talked about the car\nhow was the day\nhello");
}

/* Recall's section: the store's hits reach the prompt as one system section with their provenance, and a hit that is
   already in the recent window is not repeated. */
TEST_CASE("brain: the older messages reach the prompt as a bounded excerpt section",
          "[brain][llm][RULE-MEMORY-04][RULE-MEMORY-05][E2E-MEMORY-09]") {
    Rig r;
    r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(9, "the old car story", core::MessageDirection::outgoing), 0.9F});
    r.memory->hits.push_back({stored(10, "the car question", core::MessageDirection::incoming), 0.8F});
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.telemetry->embeddings.load() == 1);
    REQUIRE(r.telemetry->searches.load() == 1);
    REQUIRE(r.telemetry->search_hits.load() == 2);
    REQUIRE(r.telemetry->recall_searched.load() == 1);
    REQUIRE(r.telemetry->recall_skipped.load() == 0);
    REQUIRE(r.telemetry->top_scores.load() == 1);
    REQUIRE(r.telemetry->top_score.load() == 0.9F);
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4); /* persona, excerpt section, window, current */
    REQUIRE(r.llm->last_messages.at(1).role == "system");
    REQUIRE(r.llm->last_messages.at(1).content.contains("Ранее в этом разговоре:"));
    REQUIRE(r.llm->last_messages.at(1).content.contains("the old car story"));
    REQUIRE(r.llm->last_messages.at(1).content.contains("assistant:"));
    /* The duplicate stayed in the window only: it is shown once, as the turn it was. */
    REQUIRE(r.llm->last_messages.at(2).content == "the car question");
}

/* A hit is read with its neighbouring turns; two windows that share one become one chronological dialogue, and the
   Debug line records the frame and message counts without the words. */
TEST_CASE("brain: a recall hit is read with its neighbouring dialogue", "[brain][llm][RULE-MEMORY-05][E2E-MEMORY-09]") {
    btesting::LogCapture logs;
    Rig r;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(9, "anchor one", core::MessageDirection::incoming), 0.9F});
    r.memory->hits.push_back({stored(10, "anchor two", core::MessageDirection::outgoing), 0.8F});
    r.memory->windows.push_back({9,
                                 {stored(8, "earlier question", core::MessageDirection::incoming),
                                  stored(9, "anchor one", core::MessageDirection::incoming),
                                  stored(10, "anchor two", core::MessageDirection::outgoing)}});
    r.memory->windows.push_back({10,
                                 {stored(9, "anchor one", core::MessageDirection::incoming),
                                  stored(10, "anchor two", core::MessageDirection::outgoing),
                                  stored(11, "later answer", core::MessageDirection::outgoing)}});
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->contexts.load() == 2);
    REQUIRE(r.memory->anchors == std::vector<core::MessageId>{9, 10});
    std::scoped_lock ll(r.llm->mu);
    const auto& section = r.llm->last_messages.at(1).content;
    REQUIRE(section.contains("Ранее в этом разговоре:"));
    REQUIRE(section.find("earlier question") < section.find("anchor one"));
    REQUIRE(section.find("anchor one") < section.find("anchor two"));
    REQUIRE(section.find("anchor two") < section.find("later answer"));
    REQUIRE(section.find("anchor one") == section.rfind("anchor one"));
    const auto line = logs.line_containing(spdlog::level::debug, "brain: recall");
    REQUIRE(line.contains("frames=1"));
    REQUIRE(line.contains("selected=4"));
    REQUIRE_FALSE(line.contains("anchor one"));
    REQUIRE(r.llm->last_messages.at(2).content == "the recent message");
}

/* A failed window read keeps the bare hit and still answers: one Warn, the excerpt section, and no failed reply. */
TEST_CASE("brain: a failed recall window keeps the bare hit", "[brain][llm][RULE-MEMORY-05]") {
    btesting::LogCapture logs;
    Rig r;
    r.memory->history.push_back(stored(20, "the recent message", core::MessageDirection::incoming));
    r.memory->hits.push_back({stored(9, "the only hit", core::MessageDirection::incoming), 0.9F});
    r.memory->context_fail = true;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->contexts.load() == 1);
    REQUIRE(r.telemetry->searches.load() == 1);
    REQUIRE(r.telemetry->recall_searched.load() == 1);
    REQUIRE(r.llm->reply_calls.load() == 1);
    std::scoped_lock ll(r.llm->mu);
    REQUIRE(r.llm->last_messages.size() == 4);
    REQUIRE(r.llm->last_messages.at(1).content.contains("the only hit"));
    const auto line = logs.line_containing(spdlog::level::warn, "brain: recall window failed");
    REQUIRE(line.contains("message=9"));
    REQUIRE(line.contains("code=storage_query_fail"));
    REQUIRE(line.contains("keeping the hit"));
    REQUIRE_FALSE(line.contains("the only hit"));
}

/* The search returns at most eight hits, and the expansion reads no more: the ninth and tenth never cost a window. */
TEST_CASE("brain: recall expands at most the top eight hits", "[brain][llm][RULE-MEMORY-05]") {
    Rig r;
    r.memory->history.push_back(stored(100, "the recent message", core::MessageDirection::incoming));
    for (core::MessageId id = 1; id <= 10; ++id) {
        r.memory->hits.push_back({stored(id, "hit " + std::to_string(id), core::MessageDirection::incoming),
                                  1.0F - (static_cast<float>(id) * 0.01F)});
    }
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, ping());

    REQUIRE(r.memory->contexts.load() == 8);
    REQUIRE(r.memory->anchors.size() == 8);
    REQUIRE(r.memory->anchors.front() == 1);
    REQUIRE(r.memory->anchors.back() == 8);
    std::scoped_lock ll(r.llm->mu);
    const auto& section = r.llm->last_messages.at(1).content;
    REQUIRE(section.contains("hit 8\n"));
    REQUIRE_FALSE(section.contains("hit 9"));
    REQUIRE_FALSE(section.contains("hit 10"));
}

/* The gate reads the burst's last message and counts one decision: an ack, an emoji, punctuation, a three-character
   message and an empty one do not embed or search, and the reply is still generated with its window. */
TEST_CASE("brain: a low-information turn skips recall", "[brain][llm][RULE-MEMORY-05][E2E-MEMORY-09]") {
    const std::array<std::string_view, 9> texts = {"",   "ok", "lol", "brb", "ага", "+", "!!!", "\xF0\x9F\x99\x82",
                                                   "abc"};
    for (const auto text : texts) {
        btesting::LogCapture logs;
        Rig r;
        r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
        r.memory->hits.push_back({stored(9, "the old car story", core::MessageDirection::outgoing), 0.9F});
        auto brain = r.make_brain();
        brain->start();
        auto evt = event(6, std::string{text});
        r.publish_and_settle(*brain, evt);

        REQUIRE(r.llm->embed_calls.load() == 0);
        REQUIRE(r.memory->searches.load() == 0);
        REQUIRE(r.telemetry->search_hits.load() == -1);
        REQUIRE(r.telemetry->recall_skipped.load() == 1);
        REQUIRE(r.telemetry->recall_searched.load() == 0);
        REQUIRE(r.telemetry->top_scores.load() == 0);
        {
            std::scoped_lock lk(r.cap->mu);
            REQUIRE(r.cap->msgs.size() == 1);
            REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        }
        const auto line = logs.line_containing(spdlog::level::debug, "brain: recall skipped");
        REQUIRE_FALSE(line.empty());
        REQUIRE(line.contains("trace=" + evt.trace_id));
        REQUIRE(line.contains("reason=low_information"));
        if (!text.empty()) REQUIRE_FALSE(line.contains(text));
        std::scoped_lock ll(r.llm->mu);
        bool window = false;
        for (const auto& message : r.llm->last_messages) {
            REQUIRE_FALSE(message.content.contains("Ранее в этом разговоре:"));
            window = window || message.content.contains("the car question");
        }
        REQUIRE(window);
    }
}

/* Four characters, whether letters or digits, are enough to search: the threshold is pinned at four and the best
   hit's cosine is reported once on a successful search. */
TEST_CASE("brain: an informative turn searches and reports its gate decision and top score",
          "[brain][llm][RULE-MEMORY-05][E2E-MEMORY-09]") {
    for (const auto text : std::array<std::string_view, 2>{"abcd", "1234"}) {
        Rig r;
        r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
        r.memory->hits.push_back({stored(9, "the old car story", core::MessageDirection::outgoing), 0.9F});
        r.memory->hits.push_back({stored(10, "the car question", core::MessageDirection::incoming), 0.8F});
        auto brain = r.make_brain();
        brain->start();
        r.publish_and_settle(*brain, event(6, std::string{text}));

        REQUIRE(r.llm->embed_calls.load() == 1);
        REQUIRE(r.memory->searches.load() == 1);
        REQUIRE(r.telemetry->search_hits.load() == 2);
        REQUIRE(r.telemetry->recall_searched.load() == 1);
        REQUIRE(r.telemetry->recall_skipped.load() == 0);
        REQUIRE(r.telemetry->top_scores.load() == 1);
        REQUIRE(r.telemetry->top_score.load() == 0.9F);
        std::scoped_lock ll(r.llm->mu);
        REQUIRE(r.llm->last_messages.size() == 4);
        REQUIRE(r.llm->last_messages.at(1).content.contains("Ранее в этом разговоре:"));
    }
}

/* The gate skips only the embedding and the excerpts: the stored window and the facts section still reach the
   prompt, and the reply is generated once. The sender id is a contact's, so the facts tail stays off. */
TEST_CASE("brain: a skipped recall still carries the window and the facts",
          "[brain][llm][RULE-MEMORY-05][E2E-MEMORY-09]") {
    Rig r;
    r.facts_config.enabled = true;
    r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
    r.memory->facts.push_back(core::UserFact{.chat_id = 77,
                                             .key = "city",
                                             .value = "Moscow",
                                             .confidence = 0.9,
                                             .source_message_id = std::nullopt,
                                             .updated_at = {}});
    auto evt = event(6, "ok");
    evt.messages.back().sender_user_id = 11;
    auto brain = r.make_brain();
    brain->start();
    r.publish_and_settle(*brain, evt);

    REQUIRE(r.llm->embed_calls.load() == 0);
    REQUIRE(r.memory->searches.load() == 0);
    REQUIRE(r.telemetry->recall_skipped.load() == 1);
    REQUIRE(r.llm->reply_calls.load() == 1);
    std::scoped_lock ll(r.llm->mu);
    bool window = false;
    bool facts = false;
    for (const auto& message : r.llm->last_messages) {
        REQUIRE_FALSE(message.content.contains("Ранее в этом разговоре:"));
        window = window || message.content.contains("the car question");
        facts = facts || message.content.contains("Moscow");
    }
    REQUIRE(window);
    REQUIRE(facts);
}

/* Best-effort by contract: an embedding or search failure is one Warn and one counter, and the reply still goes out —
   a dimension mismatch included, because that is the case an operator fixes in config. */
TEST_CASE("brain: a failed embedding or search answers without recall",
          "[brain][llm][RULE-MEMORY-02][RULE-MEMORY-05]") {
    const auto run = [](const std::optional<core::ErrorCode>& embed_failure, bool search_failure,
                        core::EmbeddingStatus expected) {
        Rig r;
        r.memory->history.push_back(stored(10, "the car question", core::MessageDirection::incoming));
        r.llm->embed_fail_with = embed_failure;
        r.memory->search_fail = search_failure;
        auto brain = r.make_brain();
        brain->start();
        r.publish_and_settle(*brain, ping());

        {
            std::scoped_lock lk(r.cap->mu);
            REQUIRE(r.cap->msgs.size() == 1);
            REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        }
        REQUIRE(r.telemetry->last_embedding_status.load() == expected);
        std::scoped_lock ll(r.llm->mu);
        for (const auto& message : r.llm->last_messages) {
            REQUIRE(!message.content.contains("Ранее в этом разговоре:"));
        }
    };
    run(core::ErrorCode::llm_unavailable, false, core::EmbeddingStatus::error);
    run(core::ErrorCode::embedding_dimension_mismatch, false, core::EmbeddingStatus::dimension_mismatch);
    run(std::nullopt, true, core::EmbeddingStatus::ok);
}

} // namespace aw::smlq_sfw::brain
