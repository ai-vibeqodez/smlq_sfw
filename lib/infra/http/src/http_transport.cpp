/** @file http_transport.cpp libcurl easy handle per call, POST or GET; the caller's headers and the redirect's
    Location; NOSIGNAL; deadline -> http_timeout, a body past its cap -> http_body_too_large, a non-public address
    refused at connect -> http_unavailable with its one message; a stream's body read as it arrives and cut by its two
    extra deadlines, measured on the injected clock */

#include "http/http_transport.hpp"

#include "public_address.hpp"
#include "response_body_cap.hpp"
#include "response_headers.hpp"
#include "stream_deadline.hpp"

#include "telemetry/logger.hpp"

#include <curl/curl.h>
#include <fmt/core.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tel = aw::smlq_sfw::telemetry;

namespace aw::smlq_sfw::infra::http {
namespace {

/* What one buffered call keeps between libcurl's callbacks: the body, the ceiling its request named, and whether
   the ceiling was what refused a piece. */
struct BodySink {
    std::string* body = nullptr;
    std::size_t limit = 0;
    bool refused = false;
};

/* libcurl hands over decompressed bytes, so the ceiling applies to what the server inflated to, not to what it
   sent. Returning a short count is libcurl's only failure signal from a write callback; the flag is what tells the
   ceiling's refusal from a libcurl failure afterwards. */
size_t append_body(char* data, size_t size, size_t count, void* context) {
    auto& sink = *static_cast<BodySink*>(context);
    const auto taken = append_capped(*sink.body, data, size * count, sink.limit);
    if (taken == 0 && size * count > 0) sink.refused = true;
    return taken;
}

/* The header callback, one line at a time: the redirect's target and the body's media type are the two a caller
   ever reads back. The values are trimmed of their end of line, which is what libcurl hands over. */
size_t read_header(char* data, size_t size, size_t count, void* context) {
    read_response_header(std::string_view{data, size * count}, *static_cast<ResponseHeaders*>(context));
    return size * count;
}

/* libcurl's open-socket callback, for a request that refuses non-public addresses: every address the name resolved
   to is judged before a socket is opened for it, and a non-public one gets CURL_SOCKET_BAD — the callback's one way to
   say "not this address", which libcurl reports as a connection that could not be made. A public address gets the
   socket libcurl would have opened itself, with the type it handed over (CLOEXEC among its flags). The flag is what
   tells this refusal from a connection that failed on its own afterwards. */
curl_socket_t open_public_socket(void* context, curlsocktype, struct curl_sockaddr* address) {
    auto& refused = *static_cast<bool*>(context);
    if (!is_public_address(*address)) {
        refused = true;
        return CURL_SOCKET_BAD;
    }
    return socket(address->family, address->socktype, address->protocol);
}

/* The request's headers as libcurl takes them, every line checked: a control byte would end the line early and
   forge a second header, so one is refused before any connection rather than sent. */
[[nodiscard]] std::expected<std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>, std::string>
header_list(const std::vector<std::string>& lines, const std::string& content_type, bool get) {
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers{nullptr, curl_slist_free_all};
    /* curl_slist_append answers with the list's head — the first node when the list was empty, the same head
       otherwise — and with null when it fails, leaving the list where the unique_ptr can free it. */
    const auto append = [&headers](const std::string& line) {
        auto* head = curl_slist_append(headers.get(), line.c_str());
        if (head == nullptr) return false;
        if (head != headers.get()) headers.reset(head);
        return true;
    };
    if (!get && !append("Content-Type: " + content_type)) return std::unexpected("curl_slist_append failed");
    for (const auto& line : lines) {
        if (std::ranges::any_of(line, [](char c) { return std::iscntrl(static_cast<unsigned char>(c)) != 0; })) {
            return std::unexpected("a request header carries a control byte");
        }
        if (!append(line)) return std::unexpected("curl_slist_append failed");
    }
    return headers;
}

/* libcurl's global state, started once per process. curl_global_init is thread-safe to call repeatedly but
   is documented to be made before any thread is created; the first request is long after main() started, which
   is the one arrangement libcurl accepts in practice, and the function-local static serialises the callers.
   There is deliberately no curl_global_cleanup: the process owns libcurl until exit, and the cleanup would have
   to be sequenced after every easy handle is destroyed, which is the static destruction order problem. */
bool curl_started() {
    static const bool started = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    return started;
}

/* What one streamed call keeps between its callbacks. Every field is touched on the one worker thread libcurl
   performs the call on, so none needs a guard of its own. */
struct StreamSink {
    StreamSink(const steady_clock_fn& clock, const BodyReader* reader, const HttpRequest& request)
        : now(clock),
          read(reader),
          limit(request.max_body_bytes),
          first_chunk_timeout(request.first_chunk_timeout),
          idle_timeout(request.idle_timeout),
          started(clock()) {}

    const steady_clock_fn& now;
    const BodyReader* read;
    std::size_t limit;
    CURL* handle = nullptr;
    std::chrono::milliseconds first_chunk_timeout;
    std::chrono::milliseconds idle_timeout;
    std::chrono::steady_clock::time_point started;
    std::chrono::steady_clock::time_point last_arrival;
    std::string buffered; /* an error status's body, returned whole */
    std::int64_t status = 0;
    bool got_first_chunk = false;
    bool stopped = false; /* the reader ended the body */
    StreamDeadline deadline = StreamDeadline::none;
};

/* The stream's write callback. A status outside 2xx is no stream: its body is buffered exactly as `append_body`
   does, for the caller to classify, and no piece of it reaches the reader. Returning a short count is libcurl's
   one way to end a transfer from here, and `stopped` is what tells the reader's decision from the ceiling's
   refusal. */
size_t read_stream(char* data, size_t size, size_t count, void* context) {
    auto& sink = *static_cast<StreamSink*>(context);
    /* The status is known before the first body byte: the headers are in by then. */
    if (sink.status == 0) {
        // NOLINTNEXTLINE(google-runtime-int) — libcurl's C API writes a long here; a wider type would be written past.
        long status = 0;
        curl_easy_getinfo(sink.handle, CURLINFO_RESPONSE_CODE, &status);
        sink.status = status;
    }
    const auto bytes = size * count;
    if (sink.status < 200 || sink.status >= 300) return append_capped(sink.buffered, data, bytes, sink.limit);
    sink.last_arrival = sink.now();
    sink.got_first_chunk = true;
    if (!(*sink.read)(std::string_view{data, bytes})) {
        sink.stopped = true;
        return 0;
    }
    return bytes;
}

/* libcurl asks about once a second while a blocking perform waits — its loop polls with a one-second timeout and
   runs every handle each time — which is the resolution of the two deadlines. A non-zero return aborts the transfer;
   the flag is what names the deadline afterwards, since libcurl reports only CURLE_ABORTED_BY_CALLBACK. */
int check_stream_deadline(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto& sink = *static_cast<StreamSink*>(context);
    const auto now = sink.now();
    const auto elapsed = [](auto span) { return std::chrono::duration_cast<std::chrono::milliseconds>(span); };
    sink.deadline = stream_deadline(elapsed(now - sink.started), elapsed(now - sink.last_arrival), sink.got_first_chunk,
                                    sink.first_chunk_timeout, sink.idle_timeout);
    return sink.deadline == StreamDeadline::none ? 0 : 1;
}

class CurlTransport final : public IHttpTransport {
public:
    explicit CurlTransport(steady_clock_fn now)
        : now_(std::move(now)) {}

    std::expected<HttpResponse, core::Error> post(HttpRequest request) override {
        return buffered(std::move(request), false);
    }

    std::expected<HttpResponse, core::Error> get(HttpRequest request) override {
        return buffered(std::move(request), true);
    }

    std::expected<HttpResponse, core::Error> post_stream(HttpRequest request, const BodyReader& read) override {
        StreamSink sink{now_, &read, request};
        ResponseHeaders headers;
        auto status = perform(request, read_stream, &sink, &sink, false, headers, nullptr);
        /* The reader ended the body on its own word: not a failure, and the status it was reading under is the
           answer, since libcurl's is unreliable after a short write. */
        if (!status && sink.stopped) status = sink.status;
        if (!status) return std::unexpected(std::move(status.error()));
        return HttpResponse{*status, std::move(sink.buffered), std::move(headers.location),
                            std::move(headers.content_type)};
    }

private:
    /* A POST or a GET whose body is read whole: the status, the body and a redirect's target, or the transport's
       own failure. */
    [[nodiscard]] std::expected<HttpResponse, core::Error> buffered(HttpRequest request, bool get) {
        std::string response;
        BodySink sink{&response, request.max_body_bytes};
        ResponseHeaders headers;
        auto status = perform(request, append_body, &sink, nullptr, get, headers, &sink.refused);
        if (!status) return std::unexpected(std::move(status.error()));
        return HttpResponse{*status, std::move(response), std::move(headers.location), std::move(headers.content_type)};
    }

    /* One perform on a handle set up for `request`: the options every call shares, then `write` for the body and —
       for a stream — the deadline check. The answer is the HTTP status, with a redirect's target written to
       `location`; every failure is logged here, once, in the transport's own vocabulary. `body_refused` is the
       buffered sink's flag, and names the ceiling when it, not libcurl, ended the transfer. */
    template <typename Sink>
    [[nodiscard]] std::expected<std::int64_t, core::Error>
    perform(const HttpRequest& request, curl_write_callback write, Sink* sink, StreamSink* stream, bool get,
            ResponseHeaders& response_headers, const bool* body_refused) {
        const auto fail = [&request](core::ErrorCode code, std::string what) {
            tel::Error("http: transport failed trace_id={} code={}: {}", request.trace_id,
                       core::Error{code, what}.code_name(), what);
            return std::unexpected(core::Error(code, std::move(what), request.trace_id));
        };
        /* Declared before the handle, so it outlives `curl_easy_cleanup`: the open-socket callback's data points at
           it, and no option may outlive what it points at. */
        bool address_refused = false;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(), curl_easy_cleanup};
        if (!curl) return fail(core::ErrorCode::http_unavailable, "curl_easy_init failed");
        /* The caller's media type, verbatim — a multipart body names the boundary its parts were built with, and
           only the caller knows it — and then the caller's own lines: a GET sends those alone, since it has no body
           to describe. */
        auto headers = header_list(request.headers, request.content_type, get);
        if (!headers) return fail(core::ErrorCode::http_unavailable, std::move(headers.error()));

        /* Every option is checked. A rejected option is silent — libcurl keeps the default, so a misspelled or
           unsupported value would leave the handle with no deadline or with a proxy nobody configured — and the
           first failure is the one that gets reported, because the ones after it are usually its symptoms. */
        CURLcode setup_error = CURLE_OK;
        const auto set = [&curl, &setup_error](CURLoption option, auto value) {
            if (setup_error != CURLE_OK) return;
            setup_error = curl_easy_setopt(curl.get(), option, value);
        };
        /* libcurl's C API takes a long for a millisecond timeout and writes exactly that wide. */
        // NOLINTNEXTLINE(google-runtime-int) — the C API's parameter type, not a choice this file makes
        const auto millis = [](std::chrono::milliseconds timeout) { return static_cast<long>(timeout.count()); };

        set(CURLOPT_URL, request.url.c_str());
        if (get) {
            /* Stated rather than left to a fresh handle's default: the request line is a GET by option, and the
               body and the media type the request carries are not sent. */
            set(CURLOPT_HTTPGET, 1L);
        } else {
            set(CURLOPT_POSTFIELDS, request.body.c_str());
            set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
        }
        set(CURLOPT_HTTPHEADER, headers->get());
        set(CURLOPT_HEADERFUNCTION, read_header);
        set(CURLOPT_HEADERDATA, &response_headers);
        set(CURLOPT_WRITEFUNCTION, write);
        set(CURLOPT_WRITEDATA, sink);
        set(CURLOPT_CONNECTTIMEOUT_MS, millis(request.connect_timeout));
        set(CURLOPT_TIMEOUT_MS, millis(request.total_timeout));
        /* No signal handlers: the process installs its own (platform::reset_signal_handlers_to_default), and a
           DNS resolve that used SIGLONGJMP would race them. */
        set(CURLOPT_NOSIGNAL, 1L);
        set(CURLOPT_ACCEPT_ENCODING, ""); /* let the server gzip; libcurl inflates into the capped buffer */
        /* The process reads exactly one environment variable, SMLQ_CONFIG_PATH, and names no proxy for the model
           transport; libcurl reads http_proxy/HTTPS_PROXY/ALL_PROXY on its own, so an inherited one would route a
           completion, and the husband's messages, through a third party. An empty proxy plus the NOPROXY wildcard
           is libcurl's documented force-direct pair. */
        set(CURLOPT_PROXY, "");
        set(CURLOPT_NOPROXY, "*");
        /* A request for a public document refuses the host's own network at connect: the callback judges every
           address the name resolved to, and `address_refused` is what tells its refusal from a connection that failed
           on its own afterwards. */
        if (request.refuse_non_public_addresses) {
            set(CURLOPT_OPENSOCKETFUNCTION, open_public_socket);
            set(CURLOPT_OPENSOCKETDATA, &address_refused);
        }
        if (stream) {
            /* Off by default: without this the progress callback is never called. */
            set(CURLOPT_NOPROGRESS, 0L);
            set(CURLOPT_XFERINFOFUNCTION, check_stream_deadline);
            set(CURLOPT_XFERINFODATA, stream);
            stream->handle = curl.get();
        }

        if (setup_error != CURLE_OK) {
            return fail(core::ErrorCode::http_unavailable,
                        fmt::format("curl_easy_setopt: {}", curl_easy_strerror(setup_error)));
        }

        const auto result = curl_easy_perform(curl.get());
        /* A reader that ended the body leaves a short write behind, which is its decision and not libcurl's
           failure. */
        if (result != CURLE_OK && !(stream && stream->stopped)) {
            /* The callback refused an address and libcurl reports no connection made — its own code for a socket the
               callback would not open: one Warn and the code, as the ceiling's refusal below — the caller's fact to
               know is that the address was not public, not that libcurl failed. Any other outcome keeps its own branch
               below: a name with a private AAAA refused and a public A that then crossed the cap or ran out of its
               time is the cap's refusal or the deadline's. */
            if (address_refused && result == CURLE_COULDNT_CONNECT) {
                tel::Warn("http: connection refused trace_id={} code={}: {}", request.trace_id,
                          core::Error{core::ErrorCode::http_unavailable, ""}.code_name(), kNonPublicAddress);
                return std::unexpected(
                    core::Error(core::ErrorCode::http_unavailable, std::string{kNonPublicAddress}, request.trace_id));
            }
            /* The ceiling refused a piece and libcurl reported its short write: the body is over the request's cap,
               which is the caller's fact to know, not a transport that failed — so one Warn, and the code. */
            if (body_refused != nullptr && *body_refused) {
                const auto what = fmt::format("the response body crossed the {}-byte ceiling", request.max_body_bytes);
                tel::Warn("http: response body refused trace_id={} code={}: {}", request.trace_id,
                          core::Error{core::ErrorCode::http_body_too_large, what}.code_name(), what);
                return std::unexpected(core::Error(core::ErrorCode::http_body_too_large, what, request.trace_id));
            }
            if (stream && stream->deadline != StreamDeadline::none) {
                /* Which of the two is in the message, because both are `http_timeout` to a caller. */
                const auto wait_ms = stream->deadline == StreamDeadline::first_chunk
                                         ? stream->first_chunk_timeout.count()
                                         : stream->idle_timeout.count();
                const auto what = stream->deadline == StreamDeadline::first_chunk
                                      ? fmt::format("no first chunk within {} ms", wait_ms)
                                      : fmt::format("no chunk for {} ms", wait_ms);
                return fail(core::ErrorCode::http_timeout, fmt::format("curl: {}", what));
            }
            /* The deadline is the one failure a retry only makes longer, so it is named apart from the rest. */
            const auto code =
                result == CURLE_OPERATION_TIMEDOUT ? core::ErrorCode::http_timeout : core::ErrorCode::http_unavailable;
            return fail(code, fmt::format("curl: {}", curl_easy_strerror(result)));
        }
        /* libcurl's C API writes a long here; a wider type would be written past. */
        // NOLINTNEXTLINE(google-runtime-int)
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        return static_cast<std::int64_t>(status);
    }

    steady_clock_fn now_;
};

} // namespace

std::shared_ptr<IHttpTransport> make_curl_transport(steady_clock_fn now) {
    if (!curl_started()) {
        tel::Error("http: curl_global_init failed");
        return {};
    }
    return std::make_shared<CurlTransport>(std::move(now));
}

} // namespace aw::smlq_sfw::infra::http
