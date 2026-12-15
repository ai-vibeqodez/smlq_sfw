/** @file response_validator.hpp The private seam between the LLM transport and the client: validate_completion()
    turns a 2xx envelope into GenerateResponse and every other status or malformed shape into a core::Error with
    the code the handler branches on, and the status, the reply's bounds and the length cut are the same for a
    streamed answer — split out so the shapes are pinned without a transport. */

#ifndef INFRA_LLM_RESPONSE_VALIDATOR_HPP
#define INFRA_LLM_RESPONSE_VALIDATOR_HPP

/* Private to the LLM adapter: the envelope → GenerateResponse step, on its own so a test can pin it against
   the live llama.cpp shapes without a transport. */

#include "core/llm/illm_client.hpp"
#include "core/tools/tool.hpp"
#include "core/types.hpp"
#include "http/http_transport.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::infra::llm {

/* One usage count from a server's `usage` object: a missing or non-numeric value reads as zero, a value past int32 is
   clamped. Both buffered validators, the embedding validator and a stream use this one rule, so none narrows a count
   through nlohmann's `get<int32_t>()` into a negative it would carry as fact. */
[[nodiscard]] std::int32_t usage_token_count(const nlohmann::json& usage, std::string_view key);

/* A 2xx envelope, validated. Every other status and every malformed shape is an Error, logged before return.
   The distinctions the handler branches on:
     - 429                      → llm_rate_limited
     - 402, 408 and 5xx         → llm_unavailable
     - other 4xx, bad JSON, a turn cut by max_tokens (finish_reason "length"), a malformed call,
       an empty turn            → llm_invalid_response
   The server answers 200 with an empty `content` when the token budget ends mid-thought, so `finish_reason`,
   not the status, tells a complete turn from a cut one. A turn is a plain text reply, a tool-call turn, or both. */
[[nodiscard]] std::expected<core::llm::GenerateResponse, core::Error>
validate_completion(const http::HttpResponse& response, const core::TraceId& trace_id, std::string_view provider = {});

/* A model's native call written into `content` instead of the server's `tool_calls`: one
   `<invoke name="tool"><parameter name="arg">value</parameter></invoke>` per call. The server does not parse this
   form; when a tool turn arrives with no native call, the validator recovers these blocks, types their arguments
   from the exposed schemas and removes them from the text. A native call wins; a malformed block is an invalid
   response, never raw markup sent as the reply. The fallback names no model or provider. */
struct InvokeRecovery {
    std::string content;
    std::vector<core::ToolCall> calls;
};

[[nodiscard]] std::expected<InvokeRecovery, core::Error>
recover_invoke_calls(std::string content, const std::vector<core::ToolSpec>& tools, const core::TraceId& trace_id);

/* The tools-aware completion: identical to the three-argument form, then the invoke recovery above when the request
   carried tools and the envelope carried no native call. The reply bound is checked on the text that remains after
   the markup is removed. */
[[nodiscard]] std::expected<core::llm::GenerateResponse, core::Error>
validate_completion(const http::HttpResponse& response, const core::TraceId& trace_id, std::string_view provider,
                    const std::vector<core::ToolSpec>& tools);

/* A 2xx envelope of a schema request (`GenerateRequest.response_schema != reply`), validated as far as the transport
   may: the status and the cut are checked exactly as above and the answer must be one JSON object, which is handed
   back in `GenerateResponse::text`. What that object holds — the facts array, its bounds, the confidence range — is
   the caller's schema and stays the caller's check. */
[[nodiscard]] std::expected<core::llm::GenerateResponse, core::Error>
validate_schema_completion(const http::HttpResponse& response, const core::TraceId& trace_id,
                           std::string_view provider = {});

/* The code an HTTP status maps to, shared with the embedding validator so the two servers cannot drift. */
[[nodiscard]] core::ErrorCode status_code(std::int64_t status);

/* A status outside 2xx as the client's Error — logged, with the code the handler branches on — or nothing: the one
   place a status becomes a code and a line, for a buffered turn and a streamed one alike. */
[[nodiscard]] std::optional<core::Error> status_failure(std::int64_t status, const core::TraceId& trace_id,
                                                        std::string_view provider = {});

/* Whether a reply of `text` followed by `more` is still within a reply's bound of 4,096 code points. A stream asks
   before it hands a delta over, so nothing past the bound reaches the caller, who may already have sent what came
   before it. */
[[nodiscard]] bool reply_within_bound(std::string_view text, std::string_view more);

/* One reply's text against the reply's own two bounds — non-empty, at most 4,096 code points — as the answer or the
   logged refusal. A buffered turn and a streamed one are held to the same. */
[[nodiscard]] std::expected<std::string, core::Error> validate_reply_text(std::string text,
                                                                          const core::TraceId& trace_id);

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_RESPONSE_VALIDATOR_HPP
