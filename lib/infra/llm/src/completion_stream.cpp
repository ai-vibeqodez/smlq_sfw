/** @file completion_stream.cpp one streamed completion: each `data:` event's delta.content to the caller, the
    sentinel ends the read, and the answer is the text or the code the failure maps to */

#include "completion_stream.hpp"

#include "response_validator.hpp"

#include "telemetry/logger.hpp"

#include <aw/tpl/operation_canceled_exception.hpp>

#include <nlohmann/json.hpp>

#include <expected>
#include <optional>
#include <string>
#include <utility>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::llm {

CompletionStream::CompletionStream(core::TraceId trace_id, aw::tpl::threading::CancellationToken cancel,
                                   core::llm::delta_fn on_delta, std::string provider)
    : trace_id_(std::move(trace_id)),
      cancel_(std::move(cancel)),
      on_delta_(std::move(on_delta)),
      provider_(std::move(provider)) {}

bool CompletionStream::refuse(const char* what) {
    refusal_ = what;
    return false;
}

bool CompletionStream::feed(std::string_view bytes) {
    /* The ceiling a buffered answer has, held while the bytes arrive: the pending line and the assembled text are
       both inside what was fed, so neither can grow past it. */
    if (!reader_.feed(bytes, http::kMaxResponseBodyBytes)) return refuse("the stream is over 1 MiB");
    while (auto data = reader_.next()) {
        /* Between two chunks, never inside one: a chunk already handed over is the caller's. */
        if (cancel_.is_cancellation_requested()) return false;
        if (!on_event(*data)) return false;
    }
    return true;
}

bool CompletionStream::on_event(std::string_view data) {
    /* The OpenAI sentinel: the server has written the whole reply. Reading stops here instead of waiting for the
       body to close, so a server that holds the connection open after it cannot cost a complete reply its idle
       deadline. */
    if (data == "[DONE]") {
        done_ = true;
        return false;
    }
    using nlohmann::json;
    const auto chunk = json::parse(data, nullptr, false);
    if (!chunk.is_object() || !chunk.contains("choices") || !chunk.at("choices").is_array())
        return refuse("a stream chunk is not a completion");
    /* An accounting chunk may carry the usage block with no choice; it is read before the empty-choice return. */
    if (chunk.contains("usage") && chunk.at("usage").is_object()) {
        usage_reported_ = true;
        prompt_tokens_ = usage_token_count(chunk.at("usage"), "prompt_tokens");
        completion_tokens_ = usage_token_count(chunk.at("usage"), "completion_tokens");
    }
    /* No choice is no text — the accounting chunk a caller may ask for and this one never does. */
    if (chunk.at("choices").empty()) return true;
    const auto& choice = chunk.at("choices").at(0);
    if (!choice.is_object()) return refuse("a stream chunk's choice is not an object");
    if (choice.contains("finish_reason") && choice.at("finish_reason").is_string())
        finish_reason_ = choice.at("finish_reason").get<std::string>();
    /* A chunk that carries only the role, the finish or a call names no text. Calls are never parsed here: a tool
       round does not stream, so a streamed call turn ends as a reply with no text. */
    if (!choice.contains("delta") || choice.at("delta").is_null()) return true;
    if (!choice.at("delta").is_object()) return refuse("a stream chunk's delta is not an object");
    const auto& delta = choice.at("delta");
    if (!delta.contains("content") || delta.at("content").is_null()) return true;
    if (!delta.at("content").is_string()) return refuse("a stream chunk's content is not a string");
    const auto content = delta.at("content").get<std::string>();
    if (content.empty()) return true;
    /* Asked before the delta is handed over: a piece past the bound never reaches a caller that may already have
       sent what came before it. */
    if (!reply_within_bound(text_, content)) return refuse("reply is over 4096 characters");
    try {
        on_delta_(content);
    } catch (...) {
        /* The caller's code threw on the worker thread, inside libcurl's C write callback, where an exception is
           undefined behaviour: it is carried back and rethrown to the caller once the call has ended. */
        thrown_ = std::current_exception();
        return false;
    }
    text_ += content;
    ++chunks_;
    return true;
}

std::optional<core::Error> CompletionStream::outcome(const std::expected<http::HttpResponse, core::Error>& response) {
    const auto failed = [this](core::ErrorCode code, std::string what) {
        core::Error error{code, std::move(what), trace_id_};
        tel::Error("llm: stream failed trace_id={} provider='{}' code={}: {}", trace_id_, provider_, error.code_name(),
                   error.message);
        return error;
    };
    if (!response) {
        const auto& transport = response.error();
        /* A deadline is the stream's own code; which of the three it was is in the message. */
        if (transport.code == core::ErrorCode::http_timeout)
            return failed(core::ErrorCode::llm_stream_timeout, transport.message);
        /* No answer at all is the server being away; an answer that broke after it began is a reply that never
           finished, and those read as the two words the buffered call already uses. */
        if (text_.empty()) return failed(core::ErrorCode::llm_unavailable, transport.message);
        return failed(core::ErrorCode::llm_timeout, transport.message);
    }
    if (auto status = status_failure(response->status, trace_id_, provider_)) return status;
    if (refusal_ != nullptr) return failed(core::ErrorCode::llm_invalid_response, refusal_);
    if (!done_) {
        /* The body closed before the sentinel said it was complete. */
        if (text_.empty()) return failed(core::ErrorCode::llm_unavailable, "the stream ended before its first chunk");
        return failed(core::ErrorCode::llm_timeout, "the stream ended before [DONE]");
    }
    /* The server says so itself when max_tokens ended the turn: the tail is missing, and the caller is told. */
    if (finish_reason_ == "length")
        return failed(core::ErrorCode::llm_invalid_response, "reply cut by max_tokens before it was complete");
    return std::nullopt;
}

std::expected<std::string, core::Error>
CompletionStream::finish(const std::expected<http::HttpResponse, core::Error>& response) {
    /* The token outranks whatever the transport answered: a cancelled turn has no caller left to read it. */
    if (cancel_.is_cancellation_requested()) throw aw::tpl::OperationCanceledException{};
    if (thrown_) std::rethrow_exception(thrown_);
    if (auto failure = outcome(response)) return std::unexpected(std::move(*failure));
    tel::Debug("llm: stream ok trace_id={} provider='{}' chunks={} chars={}", trace_id_, provider_, chunks_,
               text_.size());
    return validate_reply_text(std::move(text_), trace_id_);
}

} // namespace aw::smlq_sfw::infra::llm
