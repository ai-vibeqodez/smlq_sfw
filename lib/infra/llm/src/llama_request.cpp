/** @file llama_request.cpp /v1/chat/completions body: the messages, the native `tools` payload or a side call's JSON
    Schema, never both; `stream` says whether the server writes the reply as it goes */

#include "llm/llama_client.hpp"

#include "telemetry/logger.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace aw::smlq_sfw::infra::llm {

/* The schemas a structured side call owns, because they are the wire contract and nobody else writes one: the
   extraction's facts array (docs/MEMORY.md § Facts), the mood proposal (§ Mood), the contact's standing proposal
   (§ Attitude) and the photo tool's two — the engineered prompt and the verdict on a picture (docs/LLM.md § Drawing:
   the photo). The caller names one; the caller
   range-checks the answer against the same bounds. The reply is not one of them — a reply turn is plain text or a tool
   call, and `ResponseSchema::reply` sends no `response_format` at all. */
namespace {

nlohmann::json facts_schema() {
    using nlohmann::json;
    return {{"type", "object"},
            {"additionalProperties", false},
            {"required", json::array({"facts"})},
            {"properties",
             {{"facts",
               {{"type", "array"},
                {"maxItems", 3},
                {"items",
                 {{"type", "object"},
                  {"additionalProperties", false},
                  {"required", json::array({"key", "value", "confidence"})},
                  {"properties",
                   {{"key", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                    {"value", {{"type", "string"}, {"minLength", 1}, {"maxLength", 512}}},
                    {"confidence", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}}}}}}}}}};
}

/* A proposal, not a claim: three numbers, each at most the whole range of its component, so a server that ignores the
   schema cannot answer a five-point swing. The engine clamps the state the deltas move, and brain refuses a field
   outside these bounds rather than clamping it. */
nlohmann::json mood_schema() {
    using nlohmann::json;
    const json component = {{"type", "number"}, {"minimum", -1}, {"maximum", 1}};
    return {{"type", "object"},
            {"additionalProperties", false},
            {"required", json::array({"valence_delta", "arousal_delta", "energy_delta"})},
            {"properties", {{"valence_delta", component}, {"arousal_delta", component}, {"energy_delta", component}}}};
}

/* A proposal about conduct, not a claim: closeness moves only upward, in 0..1, and trust in -1..1 — the ranges the
   engine's caps then narrow, so a successful injection can buy a stranger at most a tenth of trust. The engine clamps
   the state the deltas move, and brain refuses a field outside these bounds rather than clamping it. */
nlohmann::json attitude_schema() {
    using nlohmann::json;
    return {{"type", "object"},
            {"additionalProperties", false},
            {"required", json::array({"closeness_delta", "trust_delta"})},
            {"properties",
             {{"closeness_delta", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
              {"trust_delta", {{"type", "number"}, {"minimum", -1}, {"maximum", 1}}}}}};
}

/* The photo tool's engineered prompt: two strings, each within the image generator's own bound on a prompt
   (docs/LLM.md § Drawing: the image generator), so a server that honours the schema cannot answer a prompt the
   generator would refuse. The negative prompt may be empty — a template that encodes none ignores it. */
nlohmann::json photo_prompt_schema() {
    using nlohmann::json;
    return {{"type", "object"},
            {"additionalProperties", false},
            {"required", json::array({"prompt", "negative_prompt"})},
            {"properties",
             {{"prompt", {{"type", "string"}, {"minLength", 1}, {"maxLength", 2000}}},
              {"negative_prompt", {{"type", "string"}, {"maxLength", 2000}}}}}};
}

/* A judgement, not prose: whether the picture is the character in the scene, and when it is not, the one instruction
   that corrects the next prompt. The caller decides what an accepted picture costs; the server only names it. */
nlohmann::json photo_verdict_schema() {
    using nlohmann::json;
    return {{"type", "object"},
            {"additionalProperties", false},
            {"required", json::array({"accepted", "fix"})},
            {"properties", {{"accepted", {{"type", "boolean"}}}, {"fix", {{"type", "string"}, {"maxLength", 600}}}}}};
}

/* The schema a request names and the name llama.cpp logs it under. */
[[nodiscard]] std::pair<const char*, nlohmann::json> side_call_schema(core::llm::ResponseSchema schema) {
    switch (schema) {
    case core::llm::ResponseSchema::facts:
        return {"facts", facts_schema()};
    case core::llm::ResponseSchema::mood:
        return {"mood", mood_schema()};
    case core::llm::ResponseSchema::attitude:
        return {"attitude", attitude_schema()};
    case core::llm::ResponseSchema::photo_prompt:
        return {"photo_prompt", photo_prompt_schema()};
    case core::llm::ResponseSchema::photo_verdict:
        return {"photo_verdict", photo_verdict_schema()};
    case core::llm::ResponseSchema::reply:
        break;
    }
    return {"reply", nlohmann::json::object()};
}

/* One tool as OpenAI's `tools` array describes it. The parameters travel as the JSON Schema the provider wrote; a
   string that is not one would make the server reject the whole request, so it settles for "any object" instead —
   the provider's own argument check is what actually holds the line. */
nlohmann::json tool_spec(const core::ToolSpec& spec) {
    using nlohmann::json;
    auto parameters = json::parse(spec.parameters_json, nullptr, false);
    if (parameters.is_discarded() || !parameters.is_object()) parameters = json{{"type", "object"}};
    return {
        {"type", "function"},
        {"function", {{"name", spec.name}, {"description", spec.description}, {"parameters", std::move(parameters)}}}};
}

/* One chat turn: its text always, the calls it asked for when it asked, and the id a tool result answers. The template
   in docker/gemma-chat-template.jinja reads exactly these three, and an absent key is the template's "not a call
   turn" — so the two optional keys are merged in rather than written empty. */
nlohmann::json wire_message(const core::llm::ChatMessage& message) {
    using nlohmann::json;
    json wire = {{"role", message.role}, {"content", message.content}};
    if (!message.tool_calls.empty()) {
        json calls = json::array();
        for (const auto& call : message.tool_calls) {
            calls.push_back({{"id", call.id},
                             {"type", "function"},
                             {"function", {{"name", call.name}, {"arguments", call.arguments_json}}}});
        }
        wire.update(json{{"tool_calls", std::move(calls)}});
    }
    if (!message.tool_call_id.empty()) wire.update(json{{"tool_call_id", message.tool_call_id}});
    return wire;
}

} // namespace

std::string make_chat_completion_body(const core::llm::GenerateRequest& request, const LlamaClientOptions& options,
                                      std::string_view model, bool stream) {
    using nlohmann::json;
    /* A caller's bound narrows the configured output reserve and never widens it: three numbers need 64 tokens, and a
       reply keeps the 1,024 docs/LLM.md § The reply contract states. */
    const auto max_tokens = request.bound && request.bound->max_tokens > 0
                                ? std::min(request.bound->max_tokens, options.max_tokens)
                                : options.max_tokens;
    json messages = json::array();
    for (const auto& message : request.messages)
        messages.push_back(wire_message(message));
    json body = {{"model", model},         {"messages", std::move(messages)}, {"temperature", options.temperature},
                 {"top_p", options.top_p}, {"max_tokens", max_tokens},        {"stream", stream}};
    /* One grammar per request: a tool turn carries the native `tools` payload and no `response_format`, a structured
       side call carries its schema and no tools, and a plain reply carries neither. `parallel_tool_calls` says the
       model may ask for several at once; the loop runs them all. */
    if (!request.tools.empty()) {
        json tools = json::array();
        for (const auto& spec : request.tools)
            tools.push_back(tool_spec(spec));
        body.update(json{{"tools", std::move(tools)}, {"tool_choice", "auto"}, {"parallel_tool_calls", true}});
    } else if (request.response_schema != core::llm::ResponseSchema::reply) {
        const auto& [name, schema] = side_call_schema(request.response_schema);
        body.update(
            json{{"response_format", json{{"type", "json_schema"},
                                          {"json_schema", {{"name", name}, {"strict", true}, {"schema", schema}}}}}});
    }
    return body.dump();
}

} // namespace aw::smlq_sfw::infra::llm
