/** @file response_validator.cpp envelope -> GenerateResponse: a plain text turn, a tool-call turn or both;
    finish_reason "length" is a cut turn; a schema answer (facts, mood) is one JSON object, handed back as text;
    the status, the reply's bounds and the length cut a streamed answer shares */

#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;
namespace aw::smlq_sfw::infra::llm {
namespace {

/* Every rejection is one stable code and one logged line; the message names what was wrong, never the content
   (a reply is the husband's business, and a prompt may be anything). */
core::Error rejected(const core::TraceId& trace_id, const char* what) {
    tel::Error("llm: rejecting completion trace_id={}: {}", trace_id, what);
    return {core::ErrorCode::llm_invalid_response, what, trace_id};
}

std::expected<core::llm::GenerateResponse, core::Error> reject(const core::TraceId& trace_id, const char* what) {
    return std::unexpected(rejected(trace_id, what));
}

/* The reply's own bounds: a text turn is at most 4,096 characters, as characters are counted (a 4,096-character
   Cyrillic reply is 8,192 bytes and still fits), and one turn asks for at most four calls, each argument object at most
   8 KiB. Beyond either the model is refused, and the reply path answers its fallback. */
constexpr std::size_t kMaxReplyChars = 4096;
constexpr std::size_t kMaxToolCalls = 4;
constexpr std::size_t kMaxArgumentsBytes = std::size_t{8} * 1024;
/* GenerateResponse stores the counts as int32; anything larger is clamped rather than thrown away. */
constexpr std::int32_t kMaxTokenCount = std::numeric_limits<std::int32_t>::max();

/* Code points of a string json::parse produced (so the UTF-8 is valid): every byte that does not continue a
   sequence starts one. */
std::size_t code_points(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](char byte) { return (static_cast<unsigned char>(byte) & 0xC0) != 0x80; }));
}

/* A 2xx envelope's `choices[0]` message: the text, the calls it asked for and the usage counts, before the answer
   shape is looked at. Both buffered validators start here, so a reply and an extraction cannot disagree about what a
   refused status, a shortened completion or a missing message means; a stream borrows the status and the bounds. */
struct Completion {
    std::string content;
    /* The raw `tool_calls` value; null when the turn asked for nothing. The reply validator is what reads it — a
       structured side call sends no tools, so an answer that carries calls is one the caller never asked for. */
    nlohmann::json tool_calls;
    std::int32_t prompt_tokens = 0;
    std::int32_t completion_tokens = 0;
    bool usage_reported = false;
};

std::expected<Completion, core::Error> completion(const http::HttpResponse& response, const core::TraceId& trace_id,
                                                  std::string_view provider) {
    using nlohmann::json;
    if (auto failure = status_failure(response.status, trace_id, provider)) return std::unexpected(std::move(*failure));
    const auto envelope = json::parse(response.body, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object() || !envelope.contains("choices") ||
        !envelope.at("choices").is_array() || envelope.at("choices").empty() ||
        !envelope.at("choices").at(0).is_object()) {
        return std::unexpected(rejected(trace_id, "completion envelope has no choices[0]"));
    }
    const auto& choice = envelope.at("choices").at(0);
    /* A null is not a missing key to nlohmann's value(): it throws. Only "length" is consulted, so anything but
       a string reads as "not cut". */
    const auto finish = choice.contains("finish_reason") && choice.at("finish_reason").is_string()
                            ? choice.at("finish_reason").get<std::string>()
                            : std::string{};
    if (!choice.contains("message") || !choice.at("message").is_object()) {
        return std::unexpected(rejected(trace_id, "completion has no message object"));
    }
    const auto& message = choice.at("message");
    /* The server returns 200 with empty content when max_tokens ends the turn before it was complete (the thinking
       consumed the budget). Report the cut, not a parse error on an empty string. */
    if (finish == "length")
        return std::unexpected(rejected(trace_id, "reply cut by max_tokens before it was complete"));

    Completion out;
    /* A call-only turn answers with a null or an empty content, so anything but a string reads as no text. A user
       message is never written that way by the client, but the field is the server's. */
    if (message.contains("content") && message.at("content").is_string())
        out.content = message.at("content").get<std::string>();
    else if (message.contains("content") && !message.at("content").is_null())
        return std::unexpected(rejected(trace_id, "completion's message.content is not a string"));
    if (message.contains("tool_calls")) out.tool_calls = message.at("tool_calls");
    /* The usage block feeds the log, the metrics and the provider's daily counters; a missing or null count reads as
       zero, never as a reason to throw the reply away. `usage_reported` distinguishes a block the server sent from one
       it omitted, so a zero is not mistaken for an absent report. */
    if (envelope.contains("usage") && envelope.at("usage").is_object()) {
        out.usage_reported = true;
        out.prompt_tokens = usage_token_count(envelope.at("usage"), "prompt_tokens");
        out.completion_tokens = usage_token_count(envelope.at("usage"), "completion_tokens");
    }
    return out;
}

/* The calls one turn asked for, each with its arguments left as the model wrote them. An id may be absent or repeated
   — the loop synthesizes one per call — and everything else is refused: a call the model cannot describe is a turn the
   reply path retries rather than a tool the executor is asked to guess at. */
std::expected<std::vector<core::ToolCall>, core::Error> parse_calls(const nlohmann::json& raw,
                                                                    const core::TraceId& trace_id) {
    using nlohmann::json;
    std::vector<core::ToolCall> calls;
    if (raw.is_null()) return calls;
    if (!raw.is_array()) return std::unexpected(rejected(trace_id, "tool_calls is not an array"));
    if (raw.size() > kMaxToolCalls)
        return std::unexpected(rejected(trace_id, "a turn asked for more than 4 tool calls"));
    calls.reserve(raw.size());
    for (const auto& entry : raw) {
        if (!entry.is_object() || !entry.contains("function") || !entry.at("function").is_object())
            return std::unexpected(rejected(trace_id, "a tool call is not an object with a function"));
        const auto& function = entry.at("function");
        if (!function.contains("name") || !function.at("name").is_string() ||
            function.at("name").get<std::string>().empty())
            return std::unexpected(rejected(trace_id, "a tool call has no string name"));
        core::ToolCall call;
        /* An id the server omitted, repeated or wrote as a number is the loop's to synthesize; it knows the round. */
        if (entry.contains("id") && entry.at("id").is_string()) call.id = entry.at("id").get<std::string>();
        call.name = function.at("name").get<std::string>();
        /* No arguments is a call a tool with no parameters accepts, so it reads as the empty object. A server may
           also write the object inline instead of as a string; both become the text the tool's gate parses. */
        call.arguments_json = "{}";
        if (function.contains("arguments")) {
            const auto& arguments = function.at("arguments");
            if (arguments.is_string())
                call.arguments_json = arguments.get<std::string>();
            else if (arguments.is_object())
                call.arguments_json = arguments.dump();
            else
                return std::unexpected(
                    rejected(trace_id, "a tool call's arguments are neither a string nor an object"));
            const auto parsed = json::parse(call.arguments_json, nullptr, false);
            if (parsed.is_discarded() || !parsed.is_object())
                return std::unexpected(rejected(trace_id, "a tool call's arguments are not a JSON object"));
            if (call.arguments_json.size() > kMaxArgumentsBytes)
                return std::unexpected(rejected(trace_id, "a tool call's arguments are over 8 KiB"));
        }
        calls.push_back(std::move(call));
    }
    return calls;
}

} // namespace

std::int32_t usage_token_count(const nlohmann::json& usage, std::string_view key) {
    const auto found = usage.find(key);
    if (found == usage.end()) return 0;
    const auto& value = *found;
    /* Unsigned first: a uint64 past int64's range would read as a signed number it is not. */
    if (value.is_number_unsigned()) {
        const auto raw = value.get<std::uint64_t>();
        return raw > static_cast<std::uint64_t>(kMaxTokenCount) ? kMaxTokenCount : static_cast<std::int32_t>(raw);
    }
    if (!value.is_number_integer()) return 0;
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(value.get<std::int64_t>(), 0, kMaxTokenCount));
}

/* 429 is the rate limit; 402 is quota exhaustion, 408 and 5xx are the server's transient trouble and fall through like
   a connect failure or timeout. Any other non-2xx is a request this client will keep getting wrong. */
core::ErrorCode status_code(std::int64_t status) {
    if (status == 429) return core::ErrorCode::llm_rate_limited;
    if (status == 402 || status == 408 || status >= 500) return core::ErrorCode::llm_unavailable;
    return core::ErrorCode::llm_invalid_response;
}

std::optional<core::Error> status_failure(std::int64_t status, const core::TraceId& trace_id,
                                          std::string_view provider) {
    if (status >= 200 && status < 300) return std::nullopt;
    const auto code = status_code(status);
    tel::Error("llm: HTTP {} trace_id={} provider='{}' code={}", status, trace_id, provider,
               core::Error{code, ""}.code_name());
    const auto message = provider.empty() ? fmt::format("LLM returned HTTP {}", status)
                                          : fmt::format("provider '{}' returned HTTP {}", provider, status);
    return core::Error(code, message, trace_id);
}

bool reply_within_bound(std::string_view text, std::string_view more) {
    return code_points(text) + code_points(more) <= kMaxReplyChars;
}

std::expected<std::string, core::Error> validate_reply_text(std::string text, const core::TraceId& trace_id) {
    if (text.empty()) return std::unexpected(rejected(trace_id, "reply is empty"));
    if (!reply_within_bound(text, {})) return std::unexpected(rejected(trace_id, "reply is over 4096 characters"));
    return text;
}

std::expected<core::llm::GenerateResponse, core::Error>
validate_completion(const http::HttpResponse& response, const core::TraceId& trace_id, std::string_view provider) {
    auto turn = completion(response, trace_id, provider);
    if (!turn) return std::unexpected(std::move(turn.error()));
    auto calls = parse_calls(turn->tool_calls, trace_id);
    if (!calls) return std::unexpected(std::move(calls.error()));
    /* A turn with neither is nothing to answer: not a reply, not work. A text turn is the reply itself; a turn that
       asked for work may carry text too, and that text is context for the caller, not the reply. */
    if (turn->content.empty() && calls->empty()) return reject(trace_id, "a turn has neither text nor a tool call");
    if (!reply_within_bound(turn->content, {})) return reject(trace_id, "reply is over 4096 characters");

    core::llm::GenerateResponse out;
    out.reply = std::move(turn->content);
    out.tool_calls = std::move(*calls);
    out.prompt_tokens = turn->prompt_tokens;
    out.completion_tokens = turn->completion_tokens;
    out.usage_reported = turn->usage_reported;
    tel::Debug("llm: completion ok trace_id={} provider='{}' prompt_tokens={} completion_tokens={} chars={} calls={}",
               trace_id, provider, out.prompt_tokens, out.completion_tokens, out.reply.size(), out.tool_calls.size());
    return out;
}

std::expected<core::llm::GenerateResponse, core::Error> validate_schema_completion(const http::HttpResponse& response,
                                                                                   const core::TraceId& trace_id,
                                                                                   std::string_view provider) {
    using nlohmann::json;
    auto text = completion(response, trace_id, provider);
    if (!text) return std::unexpected(std::move(text.error()));
    /* The transport's whole share of a schema answer: it is one JSON object. What the object must hold is the
       caller's schema and so the caller's check — a facts array and its bounds, three deltas inside their own. */
    const auto answer = json::parse(text->content, nullptr, false);
    if (answer.is_discarded() || !answer.is_object()) return reject(trace_id, "answer is not a JSON object");

    core::llm::GenerateResponse out;
    out.text = std::move(text->content);
    out.prompt_tokens = text->prompt_tokens;
    out.completion_tokens = text->completion_tokens;
    out.usage_reported = text->usage_reported;
    tel::Debug("llm: schema completion ok trace_id={} provider='{}' prompt_tokens={} completion_tokens={}", trace_id,
               provider, out.prompt_tokens, out.completion_tokens);
    return out;
}

} // namespace aw::smlq_sfw::infra::llm
