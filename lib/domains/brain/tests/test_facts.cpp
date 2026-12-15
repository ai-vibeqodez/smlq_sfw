/** @file test_facts.cpp the facts tail: the schema call after the published reply, the store write, the contact
    exclusion, every refused answer and the shutdown path */

#include "brain/orchestrator.hpp"
#include "brain/personality.hpp"
#include "brain/turn_pipeline.hpp"
#include "core/events/channel.hpp"
#include "core/events/messaging.hpp"
#include "core/llm/illm_client.hpp"
#include "core/trace_id.hpp"

#include "character/reply_style.hpp"
#include "handlers/turn_handler.hpp"
#include "prompt/budget_prompt_builder.hpp"
#include "facts_fixture.hpp"
#include "testing.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>
#include <aw/tpl/threading/cancellation_token_source.hpp>
#include <aw/tpl/threading/tasks/spawn.hpp>
#include <aw/tpl/threading/tasks/task.hpp>
#include <aw/tpl/threading/tasks/task_group.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cllm = aw::smlq_sfw::core::llm;
namespace btesting = aw::smlq_sfw::brain::testing;

namespace aw::smlq_sfw::brain {
using facts_testing::burst;
using facts_testing::fact_json;
using facts_testing::kContact;
using facts_testing::known_fact;
using facts_testing::message;
using facts_testing::Rig;

/* The reply is on the bus before the extraction is asked: the tail must cost the reply nothing, and the two are two
   calls with two schemas. */
TEST_CASE("brain: a reply is followed by one bounded extraction that stores what it accepted", "[brain][facts]") {
    Rig r;
    auto handler = r.make_handler();
    r.llm->answer = R"({"facts": [
        {"key": "favourite_drink", "value": "зелёный чай", "confidence": 0.8},
        {"key": "occupation", "value": "инженер", "confidence": 0.5}
    ]})";
    REQUIRE(r.run(*handler, burst()) == nullptr);

    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        REQUIRE(r.cap->msgs.at(0).message.reply_to_message_id == 2);
    }
    REQUIRE(r.llm->reply_calls.load() == 1);
    REQUIRE(r.llm->extract_calls.load() == 1);

    std::scoped_lock lock(r.llm->mu);
    const auto& request = r.llm->last_extraction;
    REQUIRE(request.response_schema == cllm::ResponseSchema::facts);
    /* The plan's bound: ten seconds and at most one retry. */
    REQUIRE(request.bound.has_value());
    /* Copied out first: the extraction's numbers, checked after the presence of the bound they live in. */
    const auto bound = request.bound.value_or(cllm::GenerateBound{});
    REQUIRE(bound.timeout == std::chrono::milliseconds{10'000});
    REQUIRE(bound.retries == 1);
    /* The static prefix, the instruction and the burst — no stored facts between them. */
    REQUIRE(request.messages.size() == 3);
    REQUIRE(request.messages.at(0).role == "system");
    REQUIRE(request.messages.at(0).content == "you are a companion");
    REQUIRE(request.messages.at(1).role == "system");
    REQUIRE(request.messages.at(2).role == "user");
    REQUIRE(request.messages.at(2).content == "пью только зелёный чай\nи я инженер");

    std::scoped_lock store_lock(r.memory->mu);
    REQUIRE(r.memory->facts.size() == 2);
    const auto& drink = r.memory->facts.at(0);
    REQUIRE(drink.chat_id == 77);
    REQUIRE(drink.key == "favourite_drink");
    REQUIRE(drink.value == "зелёный чай");
    REQUIRE(drink.confidence == 0.8);
    /* The message a fact was extracted from: the burst's last one. */
    REQUIRE(drink.source_message_id == core::MessageId{2});
    REQUIRE(r.memory->facts.at(1).key == "occupation");
    REQUIRE(r.telemetry->written.load() == 2);
    REQUIRE(r.telemetry->rejected.load() == 0);
}

/* The extraction sees every stored key — floor 0, newest first, whole facts — and reuses the key the answer names, so
   the store's own upsert resolves a contradicting value instead of growing a second row. */
TEST_CASE("brain: the extraction is given the keys it already has", "[brain][facts][RULE-MEMORY-06]") {
    Rig r;
    r.memory->existing.push_back(known_fact("favourite_drink", "зелёный чай", 0.8));
    r.memory->existing.push_back(known_fact("occupation", "инженер", 0.4));
    auto handler = r.make_handler();
    r.llm->answer = R"({"facts": [{"key": "favourite_drink", "value": "кофе", "confidence": 0.9}]})";
    REQUIRE(r.run(*handler, burst()) == nullptr);

    /* The prompt's own read uses facts.min_confidence; the extraction's second read is the one with floor 0. */
    REQUIRE(r.memory->reads.load() == 2);
    REQUIRE(r.memory->asked_floor == 0.0);
    REQUIRE(r.memory->asked_limit == PromptBudget::facts_limit);
    REQUIRE(r.memory->asked_chat == core::ChatId{77});
    REQUIRE(r.llm->extract_calls.load() == 1);
    {
        std::scoped_lock lk(r.llm->mu);
        const auto& request = r.llm->last_extraction;
        REQUIRE(request.messages.size() == 4);
        REQUIRE(request.messages.at(0).content == "you are a companion");
        REQUIRE(request.messages.at(1).role == "system");
        REQUIRE(request.messages.at(1).content.contains("переиспользуй существующий key"));
        REQUIRE(request.messages.at(1).content.contains("хранилище оставит более уверенную запись"));
        REQUIRE(request.messages.at(2).role == "system");
        REQUIRE(request.messages.at(2).content == "favourite_drink: зелёный чай\noccupation: инженер");
        REQUIRE(request.messages.at(3).role == "user");
        REQUIRE(request.messages.at(3).content == "пью только зелёный чай\nи я инженер");
    }
    {
        std::scoped_lock lk(r.memory->mu);
        REQUIRE(r.memory->facts.size() == 1);
        REQUIRE(r.memory->facts.at(0).key == "favourite_drink");
        REQUIRE(r.memory->facts.at(0).value == "кофе");
    }
    REQUIRE(r.telemetry->written.load() == 1);
    REQUIRE(r.telemetry->rejected.load() == 0);
}

/* 2,000 code points is the block's cap and a fact is one line: the fourth 601-character line would cross it and is
   dropped whole, while the three newest stay exactly as stored. */
TEST_CASE("brain: the existing-facts block keeps whole facts under its bound", "[brain][facts]") {
    Rig r;
    for (int index = 0; index < 4; ++index) {
        r.memory->existing.push_back(
            known_fact("k" + std::to_string(index), std::string(597, static_cast<char>('a' + index)), 0.9));
    }
    auto handler = r.make_handler();
    REQUIRE(r.run(*handler, burst()) == nullptr);

    std::string expected;
    for (int index = 0; index < 3; ++index) {
        if (!expected.empty()) expected += '\n';
        expected += "k" + std::to_string(index) + ": " + std::string(597, static_cast<char>('a' + index));
    }
    std::scoped_lock lk(r.llm->mu);
    const auto& request = r.llm->last_extraction;
    REQUIRE(request.messages.size() == 4);
    REQUIRE(request.messages.at(2).content == expected);
    REQUIRE(request.messages.at(2).content.size() <= 2'000);
    REQUIRE_FALSE(request.messages.at(2).content.contains("k3"));
}

/* The read is best-effort like the prompt's: one Warn, and the extraction still asks the model and stores its answer
   without the block. */
TEST_CASE("brain: a failed existing-facts read still extracts", "[brain][facts]") {
    btesting::LogCapture logs;
    Rig r;
    r.memory->fail_read_with = core::ErrorCode::storage_query_fail;
    r.llm->answer = R"({"facts": [{"key": "occupation", "value": "инженер", "confidence": 0.5}]})";
    auto handler = r.make_handler();
    REQUIRE(r.run(*handler, burst()) == nullptr);

    {
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
    }
    REQUIRE(r.memory->reads.load() == 2);
    REQUIRE(r.llm->extract_calls.load() == 1);
    REQUIRE(r.telemetry->written.load() == 1);
    {
        std::scoped_lock lk(r.llm->mu);
        const auto& request = r.llm->last_extraction;
        REQUIRE(request.messages.size() == 3);
        REQUIRE(request.messages.at(0).content == "you are a companion");
        REQUIRE(request.messages.at(1).role == "system");
        REQUIRE(request.messages.at(2).role == "user");
    }
    std::size_t warnings = 0;
    for (const auto& line : logs.lines()) {
        if (line.contains("brain: existing facts unavailable")) ++warnings;
    }
    REQUIRE(warnings == 1);
    std::scoped_lock lk(r.memory->mu);
    REQUIRE(r.memory->facts.size() == 1);
    REQUIRE(r.memory->facts.at(0).key == "occupation");
}

/* A contact's chat is not his memory: the tail is skipped unless the option names them, and then it runs. */
TEST_CASE("brain: a contact's chat produces no facts unless facts.extract_contacts is set",
          "[brain][facts][RULE-MEMORY-06][E2E-MEMORY-10]") {
    {
        Rig r;
        auto handler = r.make_handler(core::FactsConfig{.enabled = true, .extract_contacts = false});
        REQUIRE(r.run(*handler, {message(1, "я люблю кофе", kContact)}) == nullptr);
        REQUIRE(r.llm->extract_calls.load() == 0);
        /* The prompt's own read still runs; the extraction's floor-0 read does not. */
        REQUIRE(r.memory->reads.load() == 1);
        REQUIRE(r.memory->asked_floor == core::FactsConfig{}.min_confidence);
        std::scoped_lock lock(r.memory->mu);
        REQUIRE(r.memory->facts.empty());
    }
    {
        Rig r; /* the explicit opt-in: the same message now feeds the store */
        auto handler = r.make_handler(core::FactsConfig{.enabled = true, .extract_contacts = true});
        r.llm->answer = R"({"facts": [{"key": "favourite_drink", "value": "кофе", "confidence": 0.9}]})";
        REQUIRE(r.run(*handler, {message(1, "я люблю кофе", kContact)}) == nullptr);
        REQUIRE(r.llm->extract_calls.load() == 1);
        REQUIRE(r.memory->reads.load() == 2);
        REQUIRE(r.memory->asked_floor == 0.0);
        REQUIRE(r.memory->asked_chat == core::ChatId{77});
        std::scoped_lock lock(r.memory->mu);
        REQUIRE(r.memory->facts.size() == 1);
        REQUIRE(r.telemetry->written.load() == 1);
    }
}

/* Every answer outside the schema is one Warn and one rejection, and the whole answer goes: the reply was published
   before any of it and stays exactly as it was. */
TEST_CASE("brain: a malformed or out-of-range extraction is one Warn and one rejection",
          "[brain][facts][RULE-MEMORY-06]") {
    const auto run = [](const std::string& answer) {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->answer = answer;
        REQUIRE(r.run(*handler, burst()) == nullptr);

        {
            std::scoped_lock lk(r.cap->mu);
            REQUIRE(r.cap->msgs.size() == 1);
            REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        }
        REQUIRE(r.telemetry->rejected.load() == 1);
        REQUIRE(r.telemetry->written.load() == 0);
        std::scoped_lock lock(r.memory->mu);
        REQUIRE(r.memory->facts.empty());
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: facts rejected").empty());
    };
    run("not json at all");
    run(R"({"violations": []})");
    run(R"({"facts": {"key": "a"}})");
    /* No fourth fact. */
    run(R"({"facts": [
        {"key": "a", "value": "1", "confidence": 0.5}, {"key": "b", "value": "2", "confidence": 0.5},
        {"key": "c", "value": "3", "confidence": 0.5}, {"key": "d", "value": "4", "confidence": 0.5}
    ]})");
    /* A confidence outside 0..1, both ways. */
    run(R"({"facts": [{"key": "a", "value": "1", "confidence": 1.5}]})");
    run(R"({"facts": [{"key": "a", "value": "1", "confidence": -0.1}]})");
    /* An unknown key inside a fact, an over-long key and an over-long value. */
    run(R"({"facts": [{"key": "a", "value": "1", "confidence": 0.5, "source": "x"}]})");
    run(fact_json(std::string(65, 'k'), "1"));
    run(fact_json("a", std::string(513, 'v')));
}

/* The tail is best-effort like recall: a failed call or a store refusal is one Warn, never a second loop, and the
   store's own `fact_confidence_invalid` is the store's to report — the handler does not re-implement it. */
TEST_CASE("brain: a failed extraction or a refused store write never touches the reply", "[brain][facts]") {
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->fail_with = core::ErrorCode::llm_unavailable;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        REQUIRE(r.telemetry->rejected.load() == 1);
        REQUIRE(r.llm->extract_calls.load() == 1);
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(r.cap->msgs.at(0).message.text == "model says hi");
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: fact extraction failed").empty());
    }
    {
        btesting::LogCapture logs;
        Rig r;
        auto handler = r.make_handler();
        r.llm->answer = R"({"facts": [{"key": "favourite_drink", "value": "чай", "confidence": 0.8}]})";
        r.memory->fail_with = core::ErrorCode::fact_confidence_invalid;
        REQUIRE(r.run(*handler, burst()) == nullptr);
        /* The store logged and counted it; the tail reports the refusal once and writes no counter of its own. */
        REQUIRE(r.telemetry->written.load() == 0);
        REQUIRE(r.telemetry->rejected.load() == 0);
        REQUIRE_FALSE(logs.line_containing(spdlog::level::warn, "brain: fact not stored").empty());
    }
}

/* Two off switches and one shutdown: `facts.enabled` false makes no extra call at all, and a stop that lands between
   the publish and the extraction cancels it through the client's own cancellation path. */
TEST_CASE("brain: the facts tail is off when the option says so, and a stop cancels it", "[brain][facts]") {
    {
        Rig r;
        auto handler = r.make_handler(core::FactsConfig{.enabled = false, .extract_contacts = true});
        REQUIRE(r.run(*handler, burst()) == nullptr);
        REQUIRE(r.llm->reply_calls.load() == 1);
        REQUIRE(r.llm->extract_calls.load() == 0);
        /* Only the prompt's own read; the extraction did not run to make its floor-0 read. */
        REQUIRE(r.memory->reads.load() == 1);
        REQUIRE(r.memory->asked_floor == core::FactsConfig{}.min_confidence);
        REQUIRE(r.telemetry->rejected.load() == 0);
    }
    {
        Rig r;
        auto handler = r.make_handler();
        r.telemetry->on_processing = [&r] { r.cancel.cancel(); };
        auto failure = r.run(*handler, burst());
        /* The reply went out; the tail was cancelled and the runner sees the ordinary shutdown exception. */
        std::scoped_lock lk(r.cap->mu);
        REQUIRE(r.cap->msgs.size() == 1);
        REQUIRE(failure != nullptr);
        /* Asserted by hand rather than through REQUIRE_THROWS_AS: `std::rethrow_exception` is `[[noreturn]]`, so the
           statement a Catch2 macro expands after the call is unreachable code (MSVC C4702, an error under /WX). */
        bool cancelled = false;
        try {
            std::rethrow_exception(failure);
        } catch (const aw::tpl::OperationCanceledException&) {
            cancelled = true;
        }
        REQUIRE(cancelled);
        std::scoped_lock store_lock(r.memory->mu);
        REQUIRE(r.memory->facts.empty());
    }
}

} // namespace aw::smlq_sfw::brain
