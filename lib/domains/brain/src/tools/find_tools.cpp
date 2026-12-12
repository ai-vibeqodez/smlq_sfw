/** @file find_tools.cpp The metatool: the argument gate, the one query, the lookup and the answer */

#include "find_tools.hpp"

#include "tools/tool_exposure.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::brain {

namespace {

using nlohmann::json;

/* What the model reads: when to call the metatool rather than name a tool, and the two fields of its own vocabulary.
   The caps are stated here and enforced in C++, never as a schema's `maxLength` (docs/LLM.md § The reply contract). */
constexpr std::string_view kDescription =
    "Найти подходящий инструмент по намерению собеседника, когда нужного действия нет в коротком списке.";

constexpr std::string_view kParameters =
    R"({"type":"object","additionalProperties":false,"required":["intent"],"properties":{"intent":{"type":"string","description":"Что собеседник хочет сделать, своими словами, до 200 знаков."},"mood":{"type":"string","description":"Настроение просьбы, если оно важно, до 120 знаков."}}})";

/* The two query terms, and `mood` empty when the model gave none. */
struct Args {
    std::string intent;
    std::string mood;
};

/* The stable spelling of a code, the vocabulary the model corrects from: the executor's own refusal object names it
   the same way. */
std::string code_name(core::ErrorCode code) {
    return std::string{core::Error{code, ""}.code_name()};
}

/* The model's arguments as the query terms, or the reason they are not: an unknown key, a wrong type, a missing or
   empty intent and a range outside the stated one are all the same refusal, and none of them runs a lookup. The text
   the model wrote is the tool's to answer with, never the log's. */
std::expected<Args, std::string> parse_arguments(std::string_view arguments_json) {
    const auto arguments = json::parse(arguments_json, nullptr, /*allow_exceptions=*/false);
    if (arguments.is_discarded() || !arguments.is_object())
        return std::unexpected("the arguments are not a JSON object");
    for (const auto& [key, value] : arguments.items()) {
        if (key != "intent" && key != "mood") return std::unexpected("unknown argument: " + key);
        if (!value.is_string()) return std::unexpected("the argument " + key + " must be a string");
    }
    if (!arguments.contains("intent")) return std::unexpected("the argument intent is required");
    const auto intent = arguments.at("intent").get<std::string>();
    if (intent.empty() || code_points(intent) > kMaxIntentChars)
        return std::unexpected("the intent is 1 to 200 characters");
    std::string mood;
    if (arguments.contains("mood")) {
        mood = arguments.at("mood").get<std::string>();
        if (code_points(mood) > kMaxMoodChars) return std::unexpected("the mood is at most 120 characters");
    }
    return Args{.intent = intent, .mood = std::move(mood)};
}

/* The answer a lookup that could not rank leaves: no tool named, and the flag that tells the model why it sees
   everything. */
ToolOutcome fallback(core::ToolLookupStatus status) {
    return ToolOutcome{
        core::ToolResult{"", json{{"found_tools", json::array()}, {"fallback", true}}.dump(), false}, {}, true, status};
}

} // namespace

core::ToolSpec find_tools_spec() {
    return core::ToolSpec{"find_tools", std::string{kDescription}, std::string{kParameters}, {}};
}

std::vector<core::ToolSpec> lookup_exposure(const core::ToolCatalog& catalog, const std::vector<std::string>& names) {
    std::vector<core::ToolSpec> ranked;
    ranked.reserve(names.size() + 1);
    ranked.push_back(find_tools_spec());
    for (const auto& name : names) {
        for (const auto& spec : catalog.specs) {
            if (spec.name != name) continue;
            ranked.push_back(spec);
            break;
        }
    }
    return fit_exposure(std::move(ranked));
}

aw::tpl::threading::tasks::Task<ToolOutcome> find_tools_call(std::shared_ptr<ToolIndex> index,
                                                             core::ToolCatalog catalog, core::TraceId trace_id,
                                                             std::string arguments_json) {
    auto parsed = parse_arguments(arguments_json);
    if (!parsed) {
        co_return ToolOutcome{core::ToolResult{"",
                                               json{{"error", std::move(parsed.error())},
                                                    {"code", code_name(core::ErrorCode::tool_arguments_invalid)}}
                                                   .dump(),
                                               true},
                              {},
                              false,
                              std::nullopt};
    }
    /* The reference's query, verbatim: the action first, the mood only when it was given, both in the catalog's
       language. It is embedded and never logged. */
    std::string query = "Действие: ";
    query += parsed->intent;
    query += '.';
    if (!parsed->mood.empty()) {
        query += " Настроение: ";
        query += parsed->mood;
        query += '.';
    }
    /* No index is the same answer as an index that could not be built: the model gets the whole catalog. */
    if (!index) co_return fallback(core::ToolLookupStatus::fallback);

    auto found = co_await index->find(std::move(catalog), trace_id, std::move(query), kMaxFoundTools);
    if (!found) co_return fallback(core::ToolLookupStatus::fallback);
    if (found->empty()) co_return fallback(core::ToolLookupStatus::empty);

    auto content = json{{"found_tools", *found}}.dump();
    co_return ToolOutcome{core::ToolResult{"", std::move(content), false}, std::move(*found), false,
                          core::ToolLookupStatus::ok};
}

} // namespace aw::smlq_sfw::brain
