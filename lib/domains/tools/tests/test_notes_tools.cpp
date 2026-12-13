/** @file test_notes_tools.cpp remember_note and search_notes: the store-then-embed write, the keyword-first answer,
    the bounds they state and the chat they never leave */

#include "core/storage/memory_store.hpp"
#include "core/tools/executor.hpp"
#include "fakes/llm_client.hpp"
#include "fakes/memory_store.hpp"
#include "fakes/telemetry.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tools = aw::smlq_sfw::tools;
namespace core = aw::smlq_sfw::core;
namespace threading = aw::tpl::threading;
using tools_test::FakeLlm;
using tools_test::FakeMemoryStore;
using tools_test::RecordingTelemetry;

namespace {

constexpr core::ChatId kChat = 424242;
constexpr core::MessageId kMessage = 77;
constexpr core::UserId kSender = 5151;

/* The two tools over a scripted store and model — no channel read side, so the catalog is exactly the notes. Both fakes
   write their calls into the one `steps` vector, which is how a case pins the order the tool made them in. */
struct Harness {
    std::vector<std::string> steps;
    std::shared_ptr<FakeMemoryStore> memory = std::make_shared<FakeMemoryStore>();
    std::shared_ptr<FakeLlm> llm = std::make_shared<FakeLlm>();
    std::shared_ptr<RecordingTelemetry> telemetry = std::make_shared<RecordingTelemetry>();
    std::shared_ptr<core::IToolExecutor> executor;

    Harness() {
        memory->steps = &steps;
        llm->steps = &steps;
        executor = tools::create_tool_executor(telemetry, nullptr, nullptr, memory, llm);
    }

    [[nodiscard]] std::expected<core::ToolResult, core::Error> call(std::string name, std::string arguments) const {
        core::ToolInvocation invocation;
        invocation.trace_id = "0123456789abcdef";
        invocation.chat_id = kChat;
        invocation.message_id = kMessage;
        invocation.sender_user_id = kSender;
        invocation.call = core::ToolCall{"call_1", std::move(name), std::move(arguments)};
        return executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    }
};

/* A store with two chats' notes in it: every read answers the rows of the chat it was asked for, which is the real
   store's `WHERE chat_id` clause. A row of another chat can then reach the tool only if the tool asked for that chat —
   the claim RULE-ACCESS-09 makes, tested rather than assumed. */
struct TwoChatStore final : FakeMemoryStore {
    std::map<core::ChatId, std::vector<core::Note>> notes;
    std::map<core::ChatId, std::vector<core::NoteHit>> hits;

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::Note>, core::Error>>
    notes_matching(core::TraceId, core::ChatId chat_id, std::string needle, std::size_t limit) override {
        keyword_queries.push_back(KeywordQuery{chat_id, std::move(needle), limit});
        const auto found = notes.find(chat_id);
        co_return found == notes.end() ? std::vector<core::Note>{} : found->second;
    }

    [[nodiscard]] aw::tpl::threading::tasks::Task<std::expected<std::vector<core::NoteHit>, core::Error>>
    similar_notes(core::TraceId, core::ChatId chat_id, std::string model, std::vector<float> query,
                  std::size_t limit) override {
        semantic_queries.push_back(SemanticQuery{chat_id, std::move(model), std::move(query), limit});
        const auto found = hits.find(chat_id);
        co_return found == hits.end() ? std::vector<core::NoteHit>{} : found->second;
    }
};

/* A code point, as the store's text bound counts them: a Russian character is two bytes. */
std::size_t code_points(std::string_view text) {
    std::size_t count = 0;
    for (const char byte : text) {
        if ((static_cast<unsigned char>(byte) & 0xC0U) != 0x80U) ++count;
    }
    return count;
}

std::string cyrillic(std::size_t count) {
    std::string text;
    text.reserve(count * 2);
    for (std::size_t index = 0; index < count; ++index)
        text += "ж";
    return text;
}

std::string refusal_code(const core::ToolResult& result) {
    return nlohmann::json::parse(result.content).at("code").get<std::string>();
}

} // namespace

TEST_CASE("tools: the notes tools are the catalog a build with no channel read side serves", "[tools]") {
    Harness h;
    const auto catalog = h.executor->list_tools({});
    REQUIRE(catalog.version == 2);
    REQUIRE(catalog.specs.size() == 2);
    REQUIRE(catalog.specs.at(0).name == "remember_note");
    REQUIRE(catalog.specs.at(1).name == "search_notes");
    for (const auto& spec : catalog.specs) {
        const auto parameters = nlohmann::json::parse(spec.parameters_json);
        REQUIRE(parameters.at("additionalProperties") == false);
        REQUIRE(parameters.at("required").size() == 1);
        REQUIRE(spec.parameters_json.find("maxLength") == std::string::npos);
    }
}

TEST_CASE("tools: remember_note stores the text, then embeds it, then answers", "[tools][RULE-ACCESS-09]") {
    Harness h;
    const auto answered = h.call("remember_note", R"({"text":"код домофона 1234#"})");
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(answered->call_id == "call_1");
    REQUIRE(nlohmann::json::parse(answered->content) == nlohmann::json{{"stored", true}});

    /* The note is the store's before the embedding is asked for: a dead embedding server can cost the note its
       meaning, never the note. */
    REQUIRE(h.steps == std::vector<std::string>{"save_note", "embed", "save_note_embedding"});
    REQUIRE(h.memory->saves.size() == 1);
    REQUIRE(h.memory->saves.front().chat_id == kChat);
    REQUIRE(h.memory->saves.front().text == "код домофона 1234#");
    REQUIRE(h.llm->inputs == std::vector<std::string>{"код домофона 1234#"});
    REQUIRE(h.memory->attachments.size() == 1);
    REQUIRE(h.memory->attachments.front().note_id == 1);
    REQUIRE(h.memory->attachments.front().model == "fake-embed");
    REQUIRE(h.memory->attachments.front().vector == std::vector<float>{1.0F, 0.0F});
}

TEST_CASE("tools: a note whose embedding failed is kept, and answered as stored", "[tools]") {
    Harness h;
    h.llm->embed_failure = core::Error{core::ErrorCode::llm_unavailable, "the embedding server is down"};

    const auto answered = h.call("remember_note", R"({"text":"сервер 10.0.0.4"})");
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(nlohmann::json::parse(answered->content) == nlohmann::json{{"stored", true}});
    REQUIRE(h.steps == std::vector<std::string>{"save_note", "embed"});
    REQUIRE(h.memory->attachments.empty());
}

TEST_CASE("tools: a full note store is a refusal the model reads, not a failed call", "[tools]") {
    Harness h;
    h.memory->save_failure = core::Error{core::ErrorCode::note_limit_reached, "the chat holds 500 notes"};

    const auto answered = h.call("remember_note", R"({"text":"ещё одна"})");
    REQUIRE(answered);
    REQUIRE(answered->is_error);
    REQUIRE(refusal_code(*answered) == "note_limit_reached");
    REQUIRE(h.steps == std::vector<std::string>{"save_note"});
}

TEST_CASE("tools: remember_note takes one text of 1-2000 code points and nothing else", "[tools]") {
    const auto both = [](std::string arguments) {
        Harness h;
        const auto answered = h.call("remember_note", std::move(arguments));
        REQUIRE(answered);
        return std::pair{answered, h.memory->saves.empty()};
    };

    const auto& [wrong_type, nothing_stored] = both(R"({"text":42})");
    REQUIRE(wrong_type->is_error);
    REQUIRE(refusal_code(*wrong_type) == "tool_arguments_invalid");
    REQUIRE(nothing_stored);

    /* The range is the tool's, stated in the description, and the store's bound stays the last line of defence. */
    const auto& [empty, empty_stored] = both(R"({"text":""})");
    REQUIRE(empty->is_error);
    REQUIRE(refusal_code(*empty) == "note_text_invalid");
    REQUIRE(empty_stored);

    const auto& [too_long, long_stored] = both(nlohmann::json{{"text", cyrillic(2001)}}.dump());
    REQUIRE(too_long->is_error);
    REQUIRE(refusal_code(*too_long) == "note_text_invalid");
    REQUIRE(long_stored);

    /* 2,000 Cyrillic characters are 4,000 bytes and 2,000 code points: the bound counts characters. */
    Harness h;
    const auto answered = h.call("remember_note", nlohmann::json{{"text", cyrillic(2000)}}.dump());
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(h.memory->saves.front().text == cyrillic(2000));
}

TEST_CASE("tools: arguments the schema does not name never reach the store", "[tools]") {
    Harness h;
    for (const auto* arguments : {R"({})", R"({"text":"x","extra":1})", R"({"note":"x"})"}) {
        const auto answered = h.call("remember_note", arguments);
        REQUIRE(answered);
        REQUIRE(answered->is_error);
        REQUIRE(refusal_code(*answered) == "tool_arguments_invalid");
    }
    REQUIRE(h.memory->saves.empty());
    REQUIRE(h.llm->inputs.empty());
}

TEST_CASE("tools: search_notes answers keyword hits first, then fills the rest by meaning", "[tools]") {
    Harness h;
    h.memory->keyword = {core::Note{2, "домофон 1234#"}};
    h.memory->semantic = {core::NoteHit{core::Note{2, "домофон 1234#"}, 0.9F},
                          core::NoteHit{core::Note{3, "сервер 10.0.0.4"}, 0.8F},
                          core::NoteHit{core::Note{4, "рейс SU 1234"}, 0.7F}};

    const auto answered = h.call("search_notes", R"({"query":"код домофона"})");
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    const auto content = nlohmann::json::parse(answered->content);
    REQUIRE(content.at("notes").size() == 3);
    REQUIRE(content.at("notes").at(0).at("text") == "домофон 1234#");
    REQUIRE(content.at("notes").at(1).at("text") == "сервер 10.0.0.4");
    REQUIRE(content.at("notes").at(2).at("text") == "рейс SU 1234");

    /* The keyword read is the chat's and the full answer's worth; the semantic one asks for the places it left. */
    REQUIRE(h.memory->keyword_queries.size() == 1);
    REQUIRE(h.memory->keyword_queries.front().chat_id == kChat);
    REQUIRE(h.memory->keyword_queries.front().needle == "код домофона");
    REQUIRE(h.memory->keyword_queries.front().limit == 5);
    REQUIRE(h.memory->semantic_queries.size() == 1);
    REQUIRE(h.memory->semantic_queries.front().chat_id == kChat);
    REQUIRE(h.memory->semantic_queries.front().limit == 4);
    REQUIRE(h.llm->inputs == std::vector<std::string>{"код домофона"});
}

TEST_CASE("tools: five keyword hits answer without an embedding", "[tools]") {
    Harness h;
    h.memory->keyword = {core::Note{1, "a"}, core::Note{2, "b"}, core::Note{3, "c"}, core::Note{4, "d"},
                         core::Note{5, "e"}};

    const auto answered = h.call("search_notes", R"({"query":"a"})");
    REQUIRE(answered);
    REQUIRE(nlohmann::json::parse(answered->content).at("notes").size() == 5);
    REQUIRE(h.steps == std::vector<std::string>{"notes_matching"});
    REQUIRE(h.memory->semantic_queries.empty());
}

TEST_CASE("tools: a note is answered as a 400-code-point snippet", "[tools]") {
    Harness h;
    h.memory->keyword = {core::Note{1, cyrillic(500)}};

    const auto answered = h.call("search_notes", R"({"query":"ж"})");
    REQUIRE(answered);
    const auto text = nlohmann::json::parse(answered->content).at("notes").at(0).at("text").get<std::string>();
    REQUIRE(code_points(text) == 401);
    REQUIRE(text.ends_with("…"));
    REQUIRE(text.substr(0, text.size() - std::string{"…"}.size()) == cyrillic(400));
}

TEST_CASE("tools: a query that is empty or over 200 code points never reaches the store", "[tools]") {
    Harness h;
    for (const auto& arguments :
         std::vector<std::string>{R"({"query":""})", nlohmann::json{{"query", cyrillic(201)}}.dump(), R"({"query":7})",
                                  R"({"query":"x","chat":1})"}) {
        const auto answered = h.call("search_notes", arguments);
        REQUIRE(answered);
        REQUIRE(answered->is_error);
        REQUIRE(refusal_code(*answered) == "tool_arguments_invalid");
    }
    REQUIRE(h.memory->keyword_queries.empty());
    REQUIRE(h.llm->inputs.empty());
}

TEST_CASE("tools: a failed embedding leaves the keyword hits alone", "[tools]") {
    Harness h;
    h.memory->keyword = {core::Note{1, "код 1234"}};
    h.llm->embed_failure = core::Error{core::ErrorCode::llm_unavailable, "the embedding server is down"};

    const auto answered = h.call("search_notes", R"({"query":"код"})");
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(nlohmann::json::parse(answered->content).at("notes").size() == 1);
    REQUIRE(h.memory->semantic_queries.empty());
}

TEST_CASE("tools: a failed keyword read is the call's failure, not an empty answer", "[tools]") {
    Harness h;
    h.memory->keyword_failure = core::Error{core::ErrorCode::storage_query_fail, "the database is gone"};

    const auto answered = h.call("search_notes", R"({"query":"код"})");
    REQUIRE_FALSE(answered);
    REQUIRE(answered.error().code == core::ErrorCode::storage_query_fail);
    REQUIRE(answered.error().trace_id == "0123456789abcdef");
}

TEST_CASE("tools: search_notes reads the triggering chat's notes alone", "[tools][RULE-ACCESS-09]") {
    Harness h;
    h.memory->keyword = {core::Note{1, "код 1234"}};

    const auto answered = h.call("search_notes", R"({"query":"код"})");
    REQUIRE(answered);
    /* Neither read takes a chat from an argument: the invocation's is the only one either can name. */
    REQUIRE(h.memory->keyword_queries.front().chat_id == kChat);
    REQUIRE(h.memory->semantic_queries.front().chat_id == kChat);
}

/* The isolation is the store's contract and the invocation's chat is what asks for it: with two chats' notes held, a
   search for one answers that chat's note alone, and the other chat's is never asked for. */
TEST_CASE("tools: a two-chat store answers a search with the turn's chat alone", "[tools][RULE-ACCESS-09]") {
    auto store = std::make_shared<TwoChatStore>();
    store->notes = {{kChat, {core::Note{1, "код домофона 1234"}}}, {kChat + 1, {core::Note{2, "код соседнего чата"}}}};
    store->hits = {{kChat, {core::NoteHit{core::Note{1, "код домофона 1234"}, 0.9F}}},
                   {kChat + 1, {core::NoteHit{core::Note{2, "код соседнего чата"}, 0.9F}}}};
    const auto executor = tools::create_tool_executor(std::make_shared<RecordingTelemetry>(), nullptr, nullptr, store,
                                                      std::make_shared<FakeLlm>());

    core::ToolInvocation invocation;
    invocation.trace_id = "0123456789abcdef";
    invocation.chat_id = kChat;
    invocation.message_id = kMessage;
    invocation.sender_user_id = kSender;
    invocation.call = core::ToolCall{"call_1", "search_notes", R"({"query":"код"})"};
    const auto answered = executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    const auto body = nlohmann::json::parse(answered->content);
    REQUIRE(body.at("notes").size() == 1);
    REQUIRE(body.at("notes").at(0).at("text") == "код домофона 1234");
    REQUIRE_FALSE(answered->content.contains("соседнего"));
    /* Both halves were asked for the turn's chat, and neither ever for the other one. */
    REQUIRE(store->keyword_queries.front().chat_id == kChat);
    REQUIRE(store->semantic_queries.front().chat_id == kChat);
    for (const auto& query : store->keyword_queries)
        REQUIRE(query.chat_id == kChat);
    for (const auto& query : store->semantic_queries)
        REQUIRE(query.chat_id == kChat);
}
