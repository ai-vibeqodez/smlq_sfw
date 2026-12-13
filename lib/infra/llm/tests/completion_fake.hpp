/** @file completion_fake.hpp The completion envelopes the llm tests write: a text turn, a tool turn, the events of
    a streamed turn, and the trace every request carries — the shapes llama.cpp answers with, built one place so the
    files agree */

#ifndef INFRA_LLM_TESTS_COMPLETION_FAKE_HPP
#define INFRA_LLM_TESTS_COMPLETION_FAKE_HPP

/* Test support for infra/llm, next to the scripted transport: an OpenAI-compatible envelope around one turn. */

#include "core/trace_id.hpp"
#include "http/http_transport.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::infra::llm::testing {

/* An OpenAI-compatible completion envelope around `content`, the way llama.cpp writes it. */
inline std::string envelope(std::string content, std::string finish_reason = "stop", std::int64_t status = 200) {
    nlohmann::json body = {{"choices",
                            {{{"finish_reason", std::move(finish_reason)},
                              {"index", 0},
                              {"message", {{"role", "assistant"}, {"content", std::move(content)}}}}}},
                           {"model", "/models/x.gguf"},
                           {"usage", {{"prompt_tokens", 7}, {"completion_tokens", 3}, {"total_tokens", 10}}}};
    return http::HttpResponse{status, body.dump(), {}}.body;
}

inline http::HttpResponse ok(std::string content) {
    return {200, envelope(std::move(content)), {}};
}

/* An envelope whose message carries `calls` as its raw `tool_calls` value and `content` as its text: the shape a
   server answers a call turn with. */
inline http::HttpResponse tool_turn(const nlohmann::json& content, nlohmann::json calls,
                                    std::string finish_reason = "tool_calls") {
    nlohmann::json message = {{"role", "assistant"}, {"content", content}, {"tool_calls", std::move(calls)}};
    nlohmann::json choice = {
        {"finish_reason", std::move(finish_reason)}, {"index", 0}, {"message", std::move(message)}};
    nlohmann::json body = {{"choices", nlohmann::json::array({std::move(choice)})},
                           {"usage", {{"prompt_tokens", 7}, {"completion_tokens", 3}}}};
    return {200, body.dump(), {}};
}

/* One call as a server writes it: `arguments` is the wire value, a JSON string or an object. */
inline nlohmann::json wire_call(std::string id, std::string name, nlohmann::json arguments) {
    if (id.empty()) {
        return {{"type", "function"}, {"function", {{"name", std::move(name)}, {"arguments", std::move(arguments)}}}};
    }
    return {{"id", std::move(id)},
            {"type", "function"},
            {"function", {{"name", std::move(name)}, {"arguments", std::move(arguments)}}}};
}

/* One server-sent event of a streamed completion, the way llama.cpp writes it: `data: {…}` and a blank line. No
   content and no finish reason is the role chunk a stream opens with; a finish reason and no content is the chunk it
   announces its end with. */
inline std::string sse(std::string content, std::string finish_reason = {}) {
    nlohmann::json delta = nlohmann::json::object();
    if (!content.empty()) delta = {{"content", std::move(content)}};
    nlohmann::json finish = finish_reason.empty() ? nlohmann::json{} : nlohmann::json(finish_reason);
    const nlohmann::json chunk = {
        {"choices", {{{"index", 0}, {"delta", std::move(delta)}, {"finish_reason", finish}}}}};
    return "data: " + chunk.dump() + "\n\n";
}

/* The sentinel that ends a stream, after its last chunk. */
inline constexpr std::string_view kDone = "data: [DONE]\n\n";

/* The trace every request carries, from the source the convention names — not a hand-built string. */
inline core::TraceId trace() {
    return core::SequentialTraceIdSource::for_index(0x0123456789abcdef);
}

} // namespace aw::smlq_sfw::infra::llm::testing

#endif // INFRA_LLM_TESTS_COMPLETION_FAKE_HPP
