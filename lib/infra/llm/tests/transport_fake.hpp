/** @file transport_fake.hpp ScriptedTransport — the IHttpTransport both LLM test files drive, buffered and streamed */

#ifndef INFRA_LLM_TESTS_TRANSPORT_FAKE_HPP
#define INFRA_LLM_TESTS_TRANSPORT_FAKE_HPP

/* The transport, scripted: every call pops the next reply, so a retry sequence is a list and not a timer. Shared by
   the completion, streaming and embedding tests; the client is the only thing any of them exercises. A stream is
   scripted as the pieces its body arrives in, so a line or a UTF-8 sequence cut across two reads is a fixture and
   not a timing. */

#include "http/http_transport.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::llm::testing {

namespace http = aw::smlq_sfw::infra::http;

/* One streamed answer as the client meets it: the status and the body in the pieces it arrives in, and then — when
   `failure` is set — no HTTP response at all, which is a connection that dropped after it had begun to answer. */
struct ScriptedStream {
    std::int64_t status;
    std::vector<std::string> pieces;
    std::optional<core::Error> failure;
};

/* A stream answered with `status`: a 2xx body is `pieces` as it arrives, any other status is buffered. */
inline ScriptedStream stream(std::int64_t status, std::vector<std::string> pieces) {
    return ScriptedStream{status, std::move(pieces), {}};
}

/* The same pieces, then no HTTP response at all: a connection that dropped after it had begun to answer. */
inline ScriptedStream stream(std::vector<std::string> pieces, core::Error failure) {
    return ScriptedStream{200, std::move(pieces), std::move(failure)};
}

class ScriptedTransport final : public http::IHttpTransport {
public:
    std::deque<std::expected<http::HttpResponse, core::Error>> replies;
    std::deque<ScriptedStream> streams;
    std::vector<std::string> urls;
    std::vector<std::string> bodies;
    std::vector<std::vector<std::string>> headers;
    std::vector<std::chrono::milliseconds> timeouts;
    std::vector<std::chrono::milliseconds> first_chunk_timeouts;
    std::vector<std::chrono::milliseconds> idle_timeouts;
    std::atomic<int> calls{0};

    std::expected<http::HttpResponse, core::Error> post(http::HttpRequest request) override {
        ++calls;
        urls.push_back(std::move(request.url));
        bodies.push_back(std::move(request.body));
        headers.push_back(std::move(request.headers));
        timeouts.push_back(request.total_timeout);
        auto reply = std::move(replies.front());
        replies.pop_front();
        return reply;
    }

    /* The transport's contract, kept by hand: a 2xx body reaches the reader piece by piece, any other status is
       buffered and never read, and a reader that says stop ends the call. */
    std::expected<http::HttpResponse, core::Error> post_stream(http::HttpRequest request,
                                                               const http::BodyReader& read) override {
        ++calls;
        urls.push_back(std::move(request.url));
        bodies.push_back(std::move(request.body));
        headers.push_back(std::move(request.headers));
        timeouts.push_back(request.total_timeout);
        first_chunk_timeouts.push_back(request.first_chunk_timeout);
        idle_timeouts.push_back(request.idle_timeout);
        auto script = std::move(streams.front());
        streams.pop_front();
        http::HttpResponse response{script.status, {}, {}};
        for (const auto& piece : script.pieces) {
            if (script.status < 200 || script.status >= 300) {
                response.body += piece;
            } else if (!read(piece)) {
                break;
            }
        }
        if (script.failure) return std::unexpected(std::move(*script.failure));
        return response;
    }
};

} // namespace aw::smlq_sfw::infra::llm::testing

#endif // INFRA_LLM_TESTS_TRANSPORT_FAKE_HPP
