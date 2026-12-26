/** @file http_transport.hpp IHttpTransport: one blocking POST, one blocking GET, and the same POST read as its body
    arrives; make_curl_transport (libcurl) */

#ifndef INFRA_HTTP_HTTP_TRANSPORT_HPP
#define INFRA_HTTP_HTTP_TRANSPORT_HPP

/* One blocking HTTP request, and nothing else: no retries, no JSON, no coroutine. It runs on an HttpWorker thread,
   never on a pool worker. An interface so a client's tests drive it with scripted replies.

   Generic on purpose: the LLM adapter was its first caller, the speech adapter is what made a module of it. What the
   body means — a chat completion, a multipart audio file — is the caller's, and so is the media type it is sent as.
   `post_stream` is the same call for a body that is worth reading before it is complete; what an arriving piece
    means is the caller's too. `get` is the second verb, for a server that answers a request for a document rather
    than a reply to a POST: a job's status, the file a job produced. */

#include "core/error.hpp"
#include "core/types.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aw::smlq_sfw::infra::http {

struct HttpResponse {
    std::int64_t status = 0;
    std::string body;
    /* The `Location` header of a 3xx answer, empty for every other status and for a redirect that names none. The
       transport never follows a redirect — where one may go is the caller's rule (the web source holds every hop to
       its HTTPS address rule) — so this is all it needs to decide. */
    std::string location;
    /* The `Content-Type` header of the answer, empty when the server sent none: one request's answer may be JSON or
       an event stream, and the caller decides from its media type. */
    std::string content_type;

    HttpResponse() = default;
    /* The four fields in one order; a caller with no content type names the first three and the media type stays
       empty, so the existing constructions of the response did not change. */
    HttpResponse(std::int64_t response_status, std::string response_body, std::string response_location,
                 std::string response_content_type = {})
        : status(response_status),
          body(std::move(response_body)),
          location(std::move(response_location)),
          content_type(std::move(response_content_type)) {}
};

/* The transport's clock, for the two stream deadlines libcurl has no option of its own for. The composition root
   passes the real steady clock. */
using steady_clock_fn = std::function<std::chrono::steady_clock::time_point()>;

/* One MiB of response body by default, after whatever the transport inflated: a completion, a transcript or a stream
   of text is a few kilobytes, and a larger one is a server nobody should keep reading. A request that expects a
   document says so with `max_body_bytes`. */
inline constexpr std::size_t kMaxResponseBodyBytes = 1U << 20U;

/* One request as it arrives at the transport. Every field is spelled here rather than passed positionally: two clients
   send two media types, and a `Content-Type` that swapped places with a timeout would be a silent bug. */
struct HttpRequest {
    std::string url;
    std::string body;
    /* What the body is. A multipart body names its own boundary here, the same one its parts are built with. */
    std::string content_type = "application/json";
    /* Further request headers, each one `Name: value` line as libcurl takes it, sent as written beside the
       Content-Type of a POST or alone on a GET: the agent a public server is told about, the media types a document
       is accepted in. A line carrying a control byte is refused before any connection, since it would forge a second
       header. */
    std::vector<std::string> headers;
    std::chrono::milliseconds connect_timeout{2000};
    std::chrono::milliseconds total_timeout{45000};
    /* A stream's two deadlines beside the total one, 0 meaning none; `post_stream` is the only call that reads
       them. The first body piece must arrive within `first_chunk_timeout` of the call's start, and no gap between
       two pieces may last `idle_timeout`: a server that writes one piece and then falls silent is cut by the second,
       where the total deadline alone would let it sit until the end. */
    std::chrono::milliseconds first_chunk_timeout{0};
    std::chrono::milliseconds idle_timeout{0};
    core::TraceId trace_id;
    /* The ceiling on the response body, after decompression. The default is the transport's own; an image download
       raises it to the bound its caller holds one file to. */
    std::size_t max_body_bytes = kMaxResponseBodyBytes;
    /* Refuse a loopback, private, link-local or unspecified address at connect: the transport then opens no socket to
       one, whatever the name resolved from, and the call fails `http_unavailable` with `kNonPublicAddress`. Off by
       default, because the operator-named hosts — the model servers, the speech and image services, the MCP endpoints —
       are private on purpose; a request for a public document turns it on. */
    bool refuse_non_public_addresses = false;
};

/* The message of the failure `refuse_non_public_addresses` causes: fixed, so a caller tells the refusal from any other
    way a connection failed — a public address that was down answers libcurl's own message instead. */
inline constexpr std::string_view kNonPublicAddress = "a non-public address";

/* Receives a 2xx body as it arrives, on the transport's thread; returns false when the reader has what it came for,
   which ends the call at once. It must not throw: it runs inside libcurl's C write callback. */
using BodyReader = std::function<bool(std::string_view)>;

class IHttpTransport {
public:
    virtual ~IHttpTransport() = default;
    /* Fails only when no HTTP response arrived (DNS, connect, reset, deadline); an HTTP error status is a
       successful response with that status, for the caller to classify. A failure carries `http_timeout` when a
       deadline was what ended it, `http_body_too_large` when the body crossed the request's cap, and
       `http_unavailable` otherwise — with the fixed message `kNonPublicAddress` when the request asked to refuse
       non-public addresses, the transport refused an address the name resolved to, and the call failed as a connection
       that could not be made; turning either into its own vocabulary is the caller's, because the transport belongs to
       no one client. */
    [[nodiscard]] virtual std::expected<HttpResponse, core::Error> post(HttpRequest request) = 0;

    /* `post`, with a 2xx body handed to `read` piece by piece instead of returned whole; any other status is a
       buffered POST's response, its body in the result for the caller to classify, and no piece of it reaches
       `read`. A reader that returns false ends the call, and the answer is still that response: a reader's decision
       is not a failure. A deadline is `http_timeout`, as in `post`. The body is capped at `kMaxResponseBodyBytes`
       either way, unless the request names its own `max_body_bytes`.
       The default is a transport that cannot read as it arrives: the whole body, in one call, after it arrived. */
    [[nodiscard]] virtual std::expected<HttpResponse, core::Error> post_stream(HttpRequest request,
                                                                               const BodyReader& read) {
        auto response = post(std::move(request));
        if (response && response->status >= 200 && response->status < 300) (void)read(std::string_view{response->body});
        return response;
    }

    /* One blocking GET: the same call as `post` with no body and no media type, its answer read whole and capped at
       the request's `max_body_bytes`. A redirect is not followed: the 3xx is the answer, its `location` set. The
       failure contract is `post`'s, and a body that crosses the cap ends the call as `http_body_too_large` with none
       of it returned. The default is a transport that cannot GET — the call fails as `http_unavailable` rather than
       travelling as a POST — so a fake that was never given the verb refuses loudly instead of answering the wrong
       request. */
    [[nodiscard]] virtual std::expected<HttpResponse, core::Error> get(HttpRequest request) {
        return std::unexpected(
            core::Error{core::ErrorCode::http_unavailable, "this transport cannot GET", std::move(request.trace_id)});
    }
};

/* libcurl, initialised once per process by the first call. Returns null when libcurl could not start. */
[[nodiscard]] std::shared_ptr<IHttpTransport> make_curl_transport(steady_clock_fn now);

} // namespace aw::smlq_sfw::infra::http

#endif // INFRA_HTTP_HTTP_TRANSPORT_HPP
