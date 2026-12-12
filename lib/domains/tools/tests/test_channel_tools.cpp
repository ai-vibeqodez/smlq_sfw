/** @file test_channel_tools.cpp The seven tools: the catalog they make, the caps they state, the chat they read,
    the allowlist of the one action, and the arguments that never reach a provider */

#include "core/channel/queries.hpp"
#include "core/events/messaging.hpp"
#include "core/tools/executor.hpp"
#include "core/types.hpp"
#include "fakes/channel_queries.hpp"
#include "fakes/llm_client.hpp"
#include "fakes/memory_store.hpp"
#include "fakes/telemetry.hpp"
#include "tools/tool_executor.hpp"

#include <aw/tobus/subscription.hpp>
#include <aw/tobus/transports/in_process_bus.hpp>
#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tools = aw::smlq_sfw::tools;
namespace core = aw::smlq_sfw::core;
namespace channel = aw::smlq_sfw::core::channel;
namespace tasks = aw::tpl::threading::tasks;
namespace threading = aw::tpl::threading;
using tools_test::FakeQueries;
using tools_test::RecordingTelemetry;

namespace {

constexpr core::ChatId kChat = 424242;
constexpr core::MessageId kMessage = 77;
constexpr core::UserId kSender = 5151;

/* The executor over a scripted channel, store and model, and a real bus, and what the bus heard: a case drives the
   same composition the app builds, so the catalog, the gate and the one action's command are production code. */
struct Harness {
    std::shared_ptr<FakeQueries> queries = std::make_shared<FakeQueries>();
    std::shared_ptr<tools_test::FakeMemoryStore> memory = std::make_shared<tools_test::FakeMemoryStore>();
    std::shared_ptr<tools_test::FakeLlm> llm = std::make_shared<tools_test::FakeLlm>();
    std::shared_ptr<RecordingTelemetry> telemetry = std::make_shared<RecordingTelemetry>();
    std::shared_ptr<aw::tobus::InProcessBus> bus = std::make_shared<aw::tobus::InProcessBus>();
    std::shared_ptr<core::IToolExecutor> executor;
    std::optional<aw::tobus::Subscription> reactions_sub;
    std::vector<channel::SetReactionCommand> reactions;
    std::mutex mutex;

    Harness() {
        executor = tools::create_tool_executor(telemetry, queries, bus, memory, llm);
        reactions_sub = bus->subscribe<channel::SetReactionCommand>(
            // NOLINTNEXTLINE(cppcoreguidelines-avoid-capturing-lambda-coroutines) — never suspends
            [this](channel::SetReactionCommand cmd) -> tasks::Task<void> {
                std::scoped_lock lock(mutex);
                reactions.push_back(std::move(cmd));
                co_return;
            });
    }

    /* One call, as the turn loop makes it: the model's id, the trace, the chat and the message the turn answers. */
    [[nodiscard]] std::expected<core::ToolResult, core::Error> call(std::string name, std::string arguments,
                                                                    core::MessageId message = kMessage) const {
        core::ToolInvocation invocation;
        invocation.trace_id = "0123456789abcdef";
        invocation.chat_id = kChat;
        invocation.message_id = message;
        invocation.sender_user_id = kSender;
        invocation.call = core::ToolCall{"call_1", std::move(name), std::move(arguments)};
        return executor->execute(std::move(invocation), threading::CancellationToken{}).result();
    }

    /* Commands are delivered on the pool; the case reads them once the bus is quiet. */
    void settle() const { bus->drain().wait(); }

    [[nodiscard]] std::vector<channel::SetReactionCommand> heard() {
        settle();
        std::scoped_lock lock(mutex);
        return reactions;
    }
};

} // namespace

TEST_CASE("tools: the seven tools are the catalog, and each states its cap", "[tools][RULE-ACCESS-09]") {
    Harness h;
    const auto catalog = h.executor->list_tools({});
    REQUIRE(catalog.version == 7);
    REQUIRE(catalog.specs.size() == 7);

    const auto find = [&catalog](std::string_view name) -> const core::ToolSpec* {
        for (const auto& spec : catalog.specs) {
            if (spec.name == name) return &spec;
        }
        return nullptr;
    };
    for (const auto* name : {"list_chats", "view_messages_around", "search_messages", "search_chats",
                             "react_with_emoji", "remember_note", "search_notes"}) {
        REQUIRE(find(name) != nullptr);
    }

    /* The caps are stated where the model reads them and nowhere else: the schema carries no `maxLength`, because the
       schema-to-grammar conversion can refuse the whole request. The numbers are the seams' own constants. */
    REQUIRE(find("list_chats")->description.find(std::to_string(channel::kMaxChats)) != std::string::npos);
    REQUIRE(find("view_messages_around")->description.find(std::to_string(channel::kMaxMessages)) != std::string::npos);
    REQUIRE(find("search_messages")->description.find(std::to_string(channel::kMaxMessages)) != std::string::npos);
    REQUIRE(find("search_chats")->description.find(std::to_string(channel::kMaxSearchedChats)) != std::string::npos);
    REQUIRE(find("remember_note")->description.find(std::to_string(core::kMaxNoteChars)) != std::string::npos);
    for (const auto* spec :
         {find("list_chats"), find("view_messages_around"), find("search_messages"), find("search_chats"),
          find("react_with_emoji"), find("remember_note"), find("search_notes")}) {
        REQUIRE(spec->parameters_json.find("maxLength") == std::string::npos);
        REQUIRE(spec->parameters_json.find("minLength") == std::string::npos);
        /* The retrieval tags: three or four comma-separated words, which a lookup embeds and the model never reads. */
        const auto tags = static_cast<std::size_t>(std::ranges::count(spec->search_text, ',')) + 1;
        REQUIRE_FALSE(spec->search_text.empty());
        REQUIRE(tags >= 3);
        REQUIRE(tags <= 4);
    }
}

TEST_CASE("tools: list_chats answers the main list as the model reads it", "[tools]") {
    Harness h;
    h.queries->chats = {tools_test::chat(1, "Мама", channel::ChatKind::private_chat, 3),
                        tools_test::chat(2, "Работа", channel::ChatKind::group, 0)};

    const auto answered = h.call("list_chats", "{}");
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(answered->call_id == "call_1");
    const auto content = nlohmann::json::parse(answered->content);
    REQUIRE(content.at("chats").size() == 2);
    REQUIRE(content.at("chats").at(0).at("title") == "Мама");
    REQUIRE(content.at("chats").at(0).at("kind") == "private");
    REQUIRE(content.at("chats").at(1).at("kind") == "group");
    REQUIRE(content.at("chats").at(1).at("id") == 2);
}

TEST_CASE("tools: view_messages_around reads only the chat and message the turn names", "[tools][RULE-ACCESS-09]") {
    Harness h;
    h.queries->messages = {tools_test::message(70, 1, "привет"), tools_test::message(77, 2, "как ты?")};

    const auto answered = h.call("view_messages_around", "{}");
    REQUIRE(answered);
    /* The one chat the invocation carries, and the one message it answers: the tool has no argument that could name
       another chat, and the seam enforces the same scope on its answer. */
    REQUIRE(h.queries->history_chats == std::vector<core::ChatId>{kChat});
    REQUIRE(h.queries->history_anchors == std::vector<core::MessageId>{kMessage});
    const auto content = nlohmann::json::parse(answered->content);
    REQUIRE(content.at("messages").at(1).at("text") == "как ты?");
    REQUIRE(content.at("messages").at(1).at("sender") == 2);
    REQUIRE(content.at("messages").at(1).at("date") == 1'700'000'000);

    /* A proactive turn answers no message, and a window around nothing is refused rather than guessed. */
    const auto proactive = h.call("view_messages_around", "{}", 0);
    REQUIRE(proactive);
    REQUIRE(proactive->is_error);
    REQUIRE(h.queries->history_chats.size() == 1);
}

TEST_CASE("tools: search_messages asks the triggering chat for the query", "[tools][RULE-ACCESS-09]") {
    Harness h;
    h.queries->messages = {tools_test::message(90, 1, "кофе было в среду")};

    const auto answered = h.call("search_messages", R"({"query":"кофе"})");
    REQUIRE(answered);
    REQUIRE(h.queries->message_chats == std::vector<core::ChatId>{kChat});
    REQUIRE(h.queries->message_queries == std::vector<std::string>{"кофе"});
    const auto content = nlohmann::json::parse(answered->content);
    REQUIRE(content.at("messages").size() == 1);
    REQUIRE(content.at("messages").at(0).at("id") == 90);
}

TEST_CASE("tools: search_chats answers titles and never a message", "[tools]") {
    Harness h;
    h.queries->chats = {tools_test::chat(9, "Кофейня", channel::ChatKind::channel, 0)};

    const auto answered = h.call("search_chats", R"({"query":"коф"})");
    REQUIRE(answered);
    REQUIRE(h.queries->chat_queries == std::vector<std::string>{"коф"});
    const auto content = nlohmann::json::parse(answered->content);
    REQUIRE(content.at("chats").at(0).at("title") == "Кофейня");
    REQUIRE(content.at("chats").at(0).contains("text") == false);
}

TEST_CASE("tools: react_with_emoji marks the turn's own message, without the variation selector",
          "[tools][RULE-ACCESS-09]") {
    Harness h;
    h.queries->reactions.all = true;

    /* The model writes the emoji with Telegram's variation selector; the tool sends the bare code point. */
    const auto answered = h.call("react_with_emoji", R"({"emoji":"❤️"})");
    REQUIRE(answered);
    REQUIRE_FALSE(answered->is_error);
    REQUIRE(h.queries->reaction_chats == std::vector<core::ChatId>{kChat});
    const auto heard = h.heard();
    REQUIRE(heard.size() == 1);
    REQUIRE(heard.front().chat_id == kChat);
    REQUIRE(heard.front().message_id == kMessage);
    REQUIRE(heard.front().emoji == "❤");
    REQUIRE(heard.front().trace_id == "0123456789abcdef");
    REQUIRE(nlohmann::json::parse(answered->content).at("emoji") == "❤");
}

TEST_CASE("tools: a reaction the chat does not offer is result text, and nothing is sent", "[tools][RULE-ACCESS-09]") {
    Harness h;
    h.queries->reactions.emoji = {"👍"};

    const auto answered = h.call("react_with_emoji", R"({"emoji":"🎉"})");
    REQUIRE(answered);
    REQUIRE(answered->is_error);
    const auto content = nlohmann::json::parse(answered->content);
    REQUIRE(content.at("error") == "this chat does not offer that reaction");
    REQUIRE(content.at("code") == "tool_unavailable");
    REQUIRE(h.heard().empty());
}

TEST_CASE("tools: the reaction allowlist is the schema's enum, and nothing else is sent", "[tools]") {
    Harness h;
    h.queries->reactions.all = true;

    const auto answered = h.call("react_with_emoji", R"({"emoji":"🍺"})");
    REQUIRE(answered);
    REQUIRE(answered->is_error);
    REQUIRE(nlohmann::json::parse(answered->content).at("code") == "tool_arguments_invalid");
    REQUIRE(h.heard().empty());

    /* The schema the model is shown is the same list: a value it was told about is one the tool accepts. */
    const auto catalog = h.executor->list_tools({});
    const auto spec =
        std::ranges::find_if(catalog.specs, [](const core::ToolSpec& s) { return s.name == "react_with_emoji"; });
    REQUIRE(spec != catalog.specs.end());
    const auto parameters = nlohmann::json::parse(spec->parameters_json);
    const auto allowed = parameters.at("properties").at("emoji").at("enum");
    REQUIRE(allowed.size() == 8);
    REQUIRE(allowed.at(0) == "👍");
}

TEST_CASE("tools: arguments the schema does not name are refused, never ignored", "[tools]") {
    Harness h;
    /* A key the tool does not take, a required one that is missing, and one of the wrong type: each is an error
       result the model corrects from, and none of them reaches the seam. */
    for (const auto& [name, arguments] :
         std::vector<std::pair<std::string, std::string>>{{"list_chats", R"({"chat":7})"},
                                                          {"view_messages_around", R"({"query":"x"})"},
                                                          {"search_messages", R"({})"},
                                                          {"search_messages", R"({"query":42})"},
                                                          {"search_chats", R"({"query":"x","extra":1})"},
                                                          {"react_with_emoji", R"({"emoji":3})"}}) {
        const auto answered = h.call(name, arguments);
        REQUIRE(answered);
        REQUIRE(answered->is_error);
        REQUIRE(nlohmann::json::parse(answered->content).at("code") == "tool_arguments_invalid");
    }
    REQUIRE(h.queries->list_calls == 0);
    REQUIRE(h.queries->message_queries.empty());
    REQUIRE(h.queries->chat_queries.empty());
    REQUIRE(h.queries->reaction_chats.empty());
}

TEST_CASE("tools: a failing query is an error the model reads, not a result", "[tools]") {
    Harness h;
    h.queries->failure = core::Error{core::ErrorCode::channel_query_fail, "the session is gone"};

    const auto answered = h.call("search_messages", R"({"query":"x"})");
    REQUIRE_FALSE(answered);
    REQUIRE(answered.error().code == core::ErrorCode::channel_query_fail);
    REQUIRE(answered.error().trace_id == "0123456789abcdef");
}

TEST_CASE("tools: every call moves one count and one latency under the registry's label", "[tools]") {
    Harness h;
    std::ignore = h.call("list_chats", "{}");
    std::ignore = h.call("list_chats", "{}");
    std::ignore = h.call("search_messages", R"({"query":"x"})");
    std::ignore = h.call("nonsense", "{}");

    /* The label is the enum the registry assigned, so a name nobody serves is `unknown` and never the model's words;
       a refusal is its own outcome, apart from an answer and from a failure. */
    using core::ToolName;
    using core::ToolStatus;
    REQUIRE(h.telemetry->calls ==
            std::vector<std::pair<ToolName, ToolStatus>>{{ToolName::list_chats, ToolStatus::ok},
                                                         {ToolName::list_chats, ToolStatus::ok},
                                                         {ToolName::search_messages, ToolStatus::ok},
                                                         {ToolName::unknown, ToolStatus::error}});
    REQUIRE(h.telemetry->observed == std::vector<ToolName>{ToolName::list_chats, ToolName::list_chats,
                                                           ToolName::search_messages, ToolName::unknown});
}

TEST_CASE("tools: a refusal is counted apart from a failure", "[tools]") {
    Harness h;
    h.queries->reactions.emoji = {"👍"};
    std::ignore = h.call("react_with_emoji", R"({"emoji":"🎉"})");
    std::ignore = h.call("search_messages", R"({"query":42})");
    h.queries->failure = core::Error{core::ErrorCode::channel_query_fail, "gone"};
    std::ignore = h.call("list_chats", "{}");

    using core::ToolName;
    using core::ToolStatus;
    REQUIRE(h.telemetry->calls ==
            std::vector<std::pair<ToolName, ToolStatus>>{{ToolName::react_with_emoji, ToolStatus::refused},
                                                         {ToolName::search_messages, ToolStatus::refused},
                                                         {ToolName::list_chats, ToolStatus::error}});
}
