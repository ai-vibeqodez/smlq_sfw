/** @file completion_stream.hpp The private seam between a streamed /v1/chat/completions body and LlamaClient:
    server-sent events in, each text delta out, and the assembled reply or the Error the handler branches on */

#ifndef INFRA_LLM_COMPLETION_STREAM_HPP
#define INFRA_LLM_COMPLETION_STREAM_HPP

/* Private to the LLM adapter: one streamed completion's state, on its own so the stream's shapes are pinned without a
   transport. The bytes arrive on the worker thread the blocking call runs on, while the coroutine that awaits it is
   suspended; nothing else touches this object in between. */

#include "core/llm/illm_client.hpp"
#include "core/types.hpp"
#include "http/http_transport.hpp"
#include "http/sse_reader.hpp"

#include <aw/tpl/threading/cancellation_token.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <exception>
#include <optional>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::llm {

class CompletionStream {
public:
    CompletionStream(core::TraceId trace_id, aw::tpl::threading::CancellationToken cancel, core::llm::delta_fn on_delta,
                     std::string provider);

    /* Whether any text reached the callback. A provider fallback is safe only before the first piece, since a stream
       cannot take back what the caller has already seen. */
    [[nodiscard]] bool delivered_text() const noexcept { return chunks_ > 0; }

    /* The usage block the server sent, if any: a stream may account for itself in its last chunk. */
    [[nodiscard]] bool usage_reported() const noexcept { return usage_reported_; }
    [[nodiscard]] std::int32_t prompt_tokens() const noexcept { return prompt_tokens_; }
    [[nodiscard]] std::int32_t completion_tokens() const noexcept { return completion_tokens_; }

    /* The body as it arrives. False ends the call at once: the sentinel was read, the token fired, a chunk was
       refused, the body crossed its ceiling, or the callback threw. Never throws — it runs inside libcurl's C write
       callback. */
    bool feed(std::string_view bytes);

    /* What the stream came to, once the transport has answered: the assembled text, or the Error — logged before it
       is returned. Rethrows the callback's own exception, and OperationCanceledException when the token fired. */
    [[nodiscard]] std::expected<std::string, core::Error>
    finish(const std::expected<http::HttpResponse, core::Error>& response);

private:
    /* One event's data payload. False ends the call; a refusal is remembered in `refusal_`. */
    bool on_event(std::string_view data);
    bool refuse(const char* what);
    /* The failure the stream ended on, or nothing. */
    [[nodiscard]] std::optional<core::Error> outcome(const std::expected<http::HttpResponse, core::Error>& response);

    core::TraceId trace_id_;
    aw::tpl::threading::CancellationToken cancel_;
    core::llm::delta_fn on_delta_;
    std::string provider_;
    http::SseReader reader_;
    std::string text_;
    std::string finish_reason_;
    std::exception_ptr thrown_;
    const char* refusal_ = nullptr;
    std::size_t chunks_ = 0;
    std::int32_t prompt_tokens_ = 0;
    std::int32_t completion_tokens_ = 0;
    bool usage_reported_ = false;
    bool done_ = false;
};

} // namespace aw::smlq_sfw::infra::llm

#endif // INFRA_LLM_COMPLETION_STREAM_HPP
