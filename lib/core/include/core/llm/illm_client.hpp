/** @file illm_client.hpp ILLMClient::generate, ::generate_streaming and ::embed — queries, never bus messages; the
    request and response types */

#ifndef CORE_LLM_ILLM_CLIENT_HPP
#define CORE_LLM_ILLM_CLIENT_HPP

/* The LLM as a query on an injected interface: a Brain handler asks for a reply or an embedding and gets a value or
   an Error, and never sees a socket, a URL or JSON. The HTTP adapter in infra/llm implements it against the reply
   and embedding model servers. */

#include "core/error.hpp"
#include "core/tools/tool.hpp"
#include "core/trace/turn_trace.hpp"
#include "core/types.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>
#include <aw/tpl/threading/tasks/task.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aw::smlq_sfw::core::llm {

/* One turn of a chat in OpenAI chat format: `role` is "system", "user", "assistant" or "tool". An assistant turn
   that asked for work carries the `tool_calls` it asked for; the `tool` turn that answers one carries the call's id
   in `tool_call_id` and its result as `content`. `content` is the plain text of the turn — the reply is no longer a
   JSON object — and is empty on a call-only assistant turn. */
struct ChatMessage {
    std::string role;
    std::string content;
    std::vector<core::ToolCall> tool_calls;
    std::string tool_call_id;
};

/* Which schema the server is told to decode to, sent as `response_format`. `reply` is a plain text turn — or a
   tool-call turn — and sends no schema at all; `facts` is the extraction's `{facts: [{key, value, confidence}]}`,
   `mood` the proposal's `{valence_delta, arousal_delta, energy_delta}`, `attitude` the contact's standing proposal
   `{closeness_delta, trust_delta}`, `photo_prompt` the photo tool's engineered `{prompt, negative_prompt}` and
   `photo_verdict` its judgement `{accepted, fix}`, whose shapes the adapter owns with
   the reply's. The schema is the request's, not the caller's to write: a caller names one, and the answer shapes stay
   the adapter's contract. A request with `tools` never sends a schema: llama.cpp applies one grammar per request, so
   a tool turn and a JSON object cannot share one. */
enum class ResponseSchema : std::uint8_t { reply, facts, mood, attitude, photo_prompt, photo_verdict };

/* The caller's own bound on one call, retries included: the reply keeps the client's configured 45 s and two
   retries, an extraction is one short extra call. Unset on the request, the configured policy applies — a bound can
   narrow it, never widen it. `max_tokens` narrows the configured output reserve the same way; 0 is the unset value
   and keeps it. */
struct GenerateBound {
    std::chrono::milliseconds timeout;
    std::size_t retries = 0;
    std::int32_t max_tokens = 0;
};

struct GenerateRequest {
    TraceId trace_id;
    std::vector<ChatMessage> messages;
    ResponseSchema response_schema = ResponseSchema::reply;
    /* The journal node this generation is; unset derives it from `response_schema`. Recall's query rewrite is a
       plain-text call that is not the reply, so it names `query_rewrite` here. */
    std::optional<core::TurnStepKind> step_kind;
    std::optional<GenerateBound> bound;
    /* The tools the model may call on this request: the exposed catalog `brain::ToolRunner` reads from
       `core::IToolExecutor::list_tools`. Empty means no tool turn is possible; with tools the request carries no
       `response_format`, because the server applies one grammar per request. */
    std::vector<core::ToolSpec> tools;
};

/* One validated turn: the plain text of it, or the calls the model asked for, or both — a turn that said something
   and then asked for work carries the text as context and the calls as the work. */
struct GenerateResponse {
    /* The assistant's text; empty on a call-only turn. For a `facts` or `mood` request both this and `tool_calls` are
       empty and the answer is in `text`. */
    std::string reply;
    /* The calls the model asked for, with their arguments exactly as it wrote them: validating them is the
       executor's gate. An id the server omitted is empty here, and the runner synthesizes one per call. */
    std::vector<core::ToolCall> tool_calls;
    /* A `facts` request's answer: the completion's text, checked to be one JSON object and nothing more. The caller
       owns the schema's own range checks, because they are its business and not the transport's. */
    std::string text;
    /* From the server's usage block, for the log, the metrics and the provider's daily counters. The server may omit
       the block; the counts are zero then and `usage_reported` is false, which is what the cap write warns about. */
    std::int32_t prompt_tokens = 0;
    std::int32_t completion_tokens = 0;
    bool usage_reported = false;
};

/* One text to embed. The dimension is the client's configured one, not the caller's decision: the model server is
   what answers 768, 1024 or whatever its model produces, and the adapter pins it against the resolved provider's dimension. */
/* ponytail: raw message text, no `search_document:`/`search_query:` prefix — a per-model prefix pair if recall quality binds. */
struct EmbeddingRequest {
    TraceId trace_id;
    std::string input;
};

/* The validated vector and the model name the request named. `model` is the resolved provider's configured model —
   the name the request sent, which the server's `--alias` echoes — so a stored vector and its query agree by
   construction and a provider fallback writes a separate space. */
struct EmbeddingResponse {
    std::string model;
    std::vector<float> vector;
    /* The usage block's prompt tokens, and whether the server sent one. A calling provider's daily counters use the
       first as its embedding tokens; the second separates a reported zero from an absent block. */
    std::int32_t prompt_tokens = 0;
    bool usage_reported = false;
};

/* One recall query against the candidate texts of its cosine search. `texts` carries only the messages the store
   returned, in its order; the returned scores are aligned with that order, one finite score per text, so a caller
   never has to match a score by a server-side rank. */
struct RerankRequest {
    TraceId trace_id;
    std::string query;
    std::vector<std::string> texts;
};

/* Receives the reply's text as the server writes it: one call per plain-text delta, in order, on the transport's
   thread while the generating coroutine is suspended — so the coroutine never touches what the callback touches. A
   delta is a whole JSON string value, never half a UTF-8 sequence. What it throws is rethrown to the caller once the
   stream has ended, because it runs where an exception must not escape. */
using delta_fn = std::function<void(std::string_view)>;

class ILLMClient {
public:
    virtual ~ILLMClient() = default;
    /* One chat completion: a plain text turn, a tool-call turn, or the JSON object a `facts`/`mood` request names.
       Transient transport failures are retried inside, under the request's bound or the configured policy; the
       caller sees the final outcome. Throws OperationCanceledException when `cancel` fires before it is ready. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<GenerateResponse, Error>>
    generate(GenerateRequest request, aw::tpl::threading::CancellationToken cancel) = 0;

    /* One chat completion read as it is written: every delta of the reply's plain text goes to `on_delta`, and the
       answer is the assembled text, held to a reply's own bounds — non-empty and at most 4,096 code points. A plain
       reply only: no schema is involved and no tool call is parsed, so it is the caller that decides when a turn
       streams and a tool round never does. One attempt and no retry, because a second stream would deliver the text
       twice; the deadlines and their code are the adapter's (docs/LLM.md § Streaming). Throws
       OperationCanceledException when `cancel` fires before it is ready.
       The default is a client that cannot stream: the buffered reply as one delta, through the `generate` above — the
       answer of every fake, and of a decorator's own `generate` when it does not say otherwise. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::string, Error>>
    generate_streaming(GenerateRequest request, aw::tpl::threading::CancellationToken cancel, delta_fn on_delta) {
        const TraceId trace_id = request.trace_id;
        auto reply = co_await generate(std::move(request), cancel);
        if (!reply) co_return std::unexpected(std::move(reply.error()));
        /* A turn that asked for work wrote no reply to stream. */
        if (reply->reply.empty())
            co_return std::unexpected(Error{ErrorCode::llm_invalid_response, "a streamed turn has no text", trace_id});
        on_delta(reply->reply);
        co_return std::move(reply->reply);
    }

    /* One embedding, without a retry: an embedding is enrichment, so the next message is cheaper than waiting out a
       second attempt. A vector whose size is not the resolved provider's configured dimension is
       `embedding_dimension_mismatch`. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<EmbeddingResponse, Error>>
    embed(EmbeddingRequest request) = 0;

    /* One rerank of recall's candidates, without a retry and on its own worker pool. The default is a client that
       cannot rerank: the caller treats it as the fail-open error path, and a fake that is not about reranking does
       not have to implement a call it never makes. */
    [[nodiscard]] virtual aw::tpl::threading::tasks::Task<std::expected<std::vector<float>, Error>>
    rerank(RerankRequest request) {
        co_return std::unexpected(Error{ErrorCode::llm_unavailable, "rerank is not supported", request.trace_id});
    }
};

} // namespace aw::smlq_sfw::core::llm

#endif // CORE_LLM_ILLM_CLIENT_HPP
