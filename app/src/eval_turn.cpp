/** @file eval_turn.cpp one eval case through the production graph, its temporary store and the real turn pipeline */

#include "eval_turn.hpp"

#include "eval_channel.hpp"
#include "eval_llm.hpp"
#include "wiring/graph.hpp"

#include "brain/echo_delay.hpp"
#include "core/channel/message.hpp"
#include "core/events/channel.hpp"
#include "core/storage/memory_store.hpp"
#include "core/trace_id.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::app {

namespace core = aw::smlq_sfw::core;

namespace {

constexpr std::chrono::seconds kTurnTimeout{180};
constexpr std::chrono::seconds kReplyGrace{10};

struct EvalHistory {
    std::string role;
    std::string content;
};

struct EvalCase {
    std::string message;
    std::vector<EvalHistory> history;
    std::string context;
    std::vector<std::pair<std::string, std::string>> facts;
    std::vector<std::string> excerpts;
    std::string system_append;
    std::vector<std::string> tools;
};

struct TempStore {
    std::filesystem::path root;
    explicit TempStore(std::filesystem::path dir)
        : root(std::move(dir)) {}
    ~TempStore() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    TempStore(const TempStore&) = delete;
    TempStore& operator=(const TempStore&) = delete;
};

struct NoStop final : StopSource {
    [[nodiscard]] bool stop_requested() const noexcept override { return false; }
    void request_stop() noexcept override {}
};

/* The eval's pacing is zero: the suite grades the prompt and the tool choice, and a random 1.5–3 s presence pause
   would only multiply the run time by the case count. */
struct ZeroDelay final : brain::EchoDelayPolicy {
    [[nodiscard]] std::chrono::milliseconds pick() override { return std::chrono::milliseconds{0}; }
};

/* Stops the graph's producers in the runtime's order even when the turn times out or returns an error. */
struct RunningGraph {
    wiring::Graph& graph;
    ~RunningGraph() {
        graph.channel->stop_accepting();
        graph.turn_intake->stop();
        graph.orchestrator->stop();
        graph.tools->stop();
        if (graph.trace_writer) graph.trace_writer->stop();
        graph.bus->drain().wait();
        graph.channel->stop().wait();
        if (graph.channel_errors) graph.channel_errors->cancel();
    }
};

std::expected<std::string, core::Error> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(
            core::Error{core::ErrorCode::config_read_fail, "cannot read the eval case '" + path.string() + "'"});
    }
    return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::expected<std::vector<std::string>, core::Error> string_list(const nlohmann::json& doc, std::string_view field) {
    const auto entry = doc.find(field);
    if (entry == doc.end()) return std::vector<std::string>{};
    if (!entry->is_array()) {
        return std::unexpected(core::Error{core::ErrorCode::invalid_operation,
                                           "eval: '" + std::string{field} + "' must be a list of strings"});
    }
    std::vector<std::string> values;
    for (const auto& value : *entry) {
        if (!value.is_string()) {
            return std::unexpected(core::Error{core::ErrorCode::invalid_operation,
                                               "eval: '" + std::string{field} + "' must be a list of strings"});
        }
        values.push_back(value.get<std::string>());
    }
    return values;
}

std::expected<std::string, core::Error> optional_string(const nlohmann::json& doc, std::string_view field) {
    const auto entry = doc.find(field);
    if (entry == doc.end()) return std::string{};
    if (!entry->is_string()) {
        return std::unexpected(
            core::Error{core::ErrorCode::invalid_operation, "eval: '" + std::string{field} + "' must be a string"});
    }
    return entry->get<std::string>();
}

std::expected<EvalCase, core::Error> parse_case(std::string_view text) {
    auto doc = nlohmann::json::parse(text.data(), text.data() + text.size(), nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return std::unexpected(core::Error{core::ErrorCode::invalid_operation, "eval: the case is not a JSON object"});
    }
    EvalCase parsed;
    const auto message = doc.find("message");
    if (message == doc.end() || !message->is_string() || message->get<std::string>().empty()) {
        return std::unexpected(
            core::Error{core::ErrorCode::invalid_operation, "eval: 'message' must be a non-empty string"});
    }
    parsed.message = message->get<std::string>();
    auto context = optional_string(doc, "context");
    if (!context) return std::unexpected(std::move(context.error()));
    parsed.context = std::move(*context);
    auto append = optional_string(doc, "system_append");
    if (!append) return std::unexpected(std::move(append.error()));
    parsed.system_append = std::move(*append);
    auto excerpts = string_list(doc, "excerpts");
    if (!excerpts) return std::unexpected(std::move(excerpts.error()));
    parsed.excerpts = std::move(*excerpts);
    auto tools = string_list(doc, "tools");
    if (!tools) return std::unexpected(std::move(tools.error()));
    parsed.tools = std::move(*tools);

    const auto history = doc.find("history");
    if (history != doc.end()) {
        if (!history->is_array()) {
            return std::unexpected(core::Error{core::ErrorCode::invalid_operation, "eval: 'history' must be a list"});
        }
        for (const auto& item : *history) {
            if (!item.is_object()) {
                return std::unexpected(
                    core::Error{core::ErrorCode::invalid_operation, "eval: every history item must be an object"});
            }
            const auto role = item.find("role");
            const auto content = item.find("content");
            if (role == item.end() || content == item.end() || !role->is_string() || !content->is_string() ||
                (role->get<std::string>() != "user" && role->get<std::string>() != "assistant")) {
                return std::unexpected(core::Error{core::ErrorCode::invalid_operation,
                                                   "eval: every history item needs a user/assistant role and string "
                                                   "content"});
            }
            parsed.history.push_back(EvalHistory{role->get<std::string>(), content->get<std::string>()});
        }
    }
    const auto facts = doc.find("facts");
    if (facts != doc.end()) {
        if (!facts->is_object()) {
            return std::unexpected(
                core::Error{core::ErrorCode::invalid_operation, "eval: 'facts' must map keys to strings"});
        }
        for (const auto& [key, value] : facts->items()) {
            if (!value.is_string()) {
                return std::unexpected(
                    core::Error{core::ErrorCode::invalid_operation, "eval: 'facts' must map keys to strings"});
            }
            parsed.facts.emplace_back(key, value.get<std::string>());
        }
    }
    return parsed;
}

std::expected<core::Timestamp, core::Error> seed_messages(core::IMemoryStore& memory, const EvalCase& eval_case,
                                                          core::TraceId trace, core::ChatId chat,
                                                          core::UserId husband) {
    auto at = std::chrono::time_point_cast<core::Timestamp::duration>(std::chrono::system_clock::now() -
                                                                      std::chrono::minutes{60});
    core::MessageId id = 1;
    const auto add = [&](std::string text, core::MessageDirection direction) -> std::expected<void, core::Error> {
        core::MemoryMessage message;
        message.chat_id = chat;
        message.message_id = id++;
        message.sender_user_id = direction == core::MessageDirection::incoming ? husband : core::UserId{};
        message.direction = direction;
        message.text = std::move(text);
        message.created_at = at;
        at += std::chrono::seconds{1};
        auto saved = memory.save(trace, std::move(message)).result();
        if (!saved) return std::unexpected(std::move(saved.error()));
        return {};
    };
    for (const auto& excerpt : eval_case.excerpts) {
        if (auto saved = add(excerpt, core::MessageDirection::incoming); !saved) return std::unexpected(saved.error());
    }
    for (const auto& item : eval_case.history) {
        const auto direction =
            item.role == "assistant" ? core::MessageDirection::outgoing : core::MessageDirection::incoming;
        if (auto saved = add(item.content, direction); !saved) return std::unexpected(saved.error());
    }
    for (const auto& [key, value] : eval_case.facts) {
        core::UserFact fact;
        fact.chat_id = chat;
        fact.key = key;
        fact.value = value;
        fact.confidence = 1.0;
        fact.updated_at = at;
        auto saved = memory.upsert_fact(trace, std::move(fact)).result();
        if (!saved) return std::unexpected(std::move(saved.error()));
    }
    return at;
}

} // namespace

std::expected<EvalTurnResult, core::Error>
run_eval_turn(const core::Config& config, const std::filesystem::path& case_path, const EvalTurnDeps& deps) {
    if (config.telegram.husband_user_id <= 0) {
        return std::unexpected(core::Error{core::ErrorCode::invalid_operation,
                                           "eval: the config needs telegram.husband_user_id to run a turn"});
    }
    auto text = read_file(case_path);
    if (!text) return std::unexpected(std::move(text.error()));
    auto eval_case = parse_case(*text);
    if (!eval_case) return std::unexpected(std::move(eval_case.error()));

    const auto trace = core::make_random_trace_id_fn()();
    const auto root = std::filesystem::temp_directory_path() / ("smlq_eval_" + trace);
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error) {
        return std::unexpected(
            core::Error{core::ErrorCode::config_read_fail, "eval: cannot create the temporary store directory"});
    }
    TempStore temporary{root};

    core::Config cfg = config;
    cfg.storage.path = (root / "state.sqlite3").string();
    cfg.telemetry_enabled = false;
    cfg.brain.live_reply = false;
    cfg.brain.typos_enabled = false;
    cfg.facts.enabled = false;
    if (!eval_case->system_append.empty()) cfg.llm.system_prompt += "\n\n" + eval_case->system_append;
    if (!eval_case->context.empty()) cfg.llm.system_prompt += "\n\n" + eval_case->context;

    auto control = std::make_shared<EvalChannelControl>();
    auto recorder = std::make_shared<EvalTraceWriter>();
    std::shared_ptr<EvalLlm> recorded;
    wiring::GraphDeps graph_deps;
    graph_deps.llm = deps.llm;
    graph_deps.llm_temperature = deps.temperature;
    graph_deps.llm_max_tokens = deps.max_tokens;
    graph_deps.trace_writer = recorder;
    graph_deps.wrap_llm = [&recorded](std::shared_ptr<core::llm::ILLMClient> inner) {
        recorded = std::make_shared<EvalLlm>(std::move(inner));
        return recorded;
    };
    graph_deps.wrap_tools = [names = eval_case->tools](std::shared_ptr<core::IToolExecutor> inner) {
        return std::make_shared<EvalToolExecutor>(std::move(inner), names);
    };
    graph_deps.orchestrator.echo_delay = std::make_shared<ZeroDelay>();
    NoStop stop;
    auto state = std::make_shared<wiring::RunState>(stop);
    auto factory = [control](std::shared_ptr<aw::tobus::IEventBus> bus, const core::TelegramConfig&,
                             std::shared_ptr<core::ITelemetry>, const core::MediaConfig&,
                             std::shared_ptr<core::IAuditStore>) {
        return make_eval_channel_parts(std::move(bus), control);
    };
    auto built = wiring::build_graph(cfg, factory, state, graph_deps);
    if (!built) {
        return std::unexpected(
            core::Error{core::ErrorCode::invalid_operation,
                        "eval: the graph could not be built (exit " + std::to_string(built.error()) + ")"});
    }
    const std::unique_ptr<wiring::Graph> graph = std::move(*built);
    if (!recorded) {
        return std::unexpected(
            core::Error{core::ErrorCode::invalid_operation, "eval: the model wrapper was not built"});
    }
    const auto catalog = graph->tools->list_tools(trace);
    for (const auto& name : eval_case->tools) {
        const auto found =
            std::ranges::find_if(catalog.specs, [&name](const core::ToolSpec& spec) { return spec.name == name; });
        if (found == catalog.specs.end()) {
            return std::unexpected(
                core::Error{core::ErrorCode::invalid_operation, "eval: no tool named '" + name + "' in this build"});
        }
    }
    const auto husband = config.telegram.husband_user_id;
    const auto chat = core::ChatId{husband};
    auto seeded = seed_messages(*graph->memory, *eval_case, trace, chat, husband);
    if (!seeded) return std::unexpected(std::move(seeded.error()));
    const auto current_id = static_cast<core::MessageId>(eval_case->excerpts.size() + eval_case->history.size() + 1);
    const auto received_at = std::chrono::time_point_cast<core::Timestamp::duration>(std::chrono::system_clock::now());

    graph->orchestrator->start();
    graph->channel->start().wait();
    RunningGraph running{*graph};
    core::channel::MessageReceivedEvent event;
    event.trace_id = trace;
    event.message.chat_id = chat;
    event.message.message_id = current_id;
    event.message.sender_user_id = husband;
    event.message.received_at = received_at;
    event.message.text = eval_case->message;
    graph->bus->publish(std::move(event));

    if (!recorder->wait_terminal(kTurnTimeout)) {
        return std::unexpected(core::Error{core::ErrorCode::tool_timeout, "eval: the turn did not finish in time"});
    }
    if (!control->wait_reply(kReplyGrace)) {
        return std::unexpected(core::Error{core::ErrorCode::invalid_operation, "eval: the turn produced no reply"});
    }
    std::string reply;
    const auto pieces = control->replies();
    for (std::size_t index = 0; index < pieces.size(); ++index) {
        if (index != 0) reply += "\n";
        reply += pieces.at(index);
    }
    const auto [tokens_in, tokens_out] = recorded->tokens();
    EvalTurnResult result;
    result.reply = std::move(reply);
    result.tool_calls = recorded->tool_calls();
    result.state = recorder->confirmation() ? "CONFIRM" : "SEND";
    result.tokens_in = tokens_in;
    result.tokens_out = tokens_out;
    return result;
}

std::string eval_turn_json(const EvalTurnResult& result) {
    return nlohmann::json{{"reply", result.reply},
                          {"tool_calls", result.tool_calls},
                          {"state", result.state},
                          {"tokens_in", result.tokens_in},
                          {"tokens_out", result.tokens_out}}
        .dump();
}

} // namespace aw::smlq_sfw::app
