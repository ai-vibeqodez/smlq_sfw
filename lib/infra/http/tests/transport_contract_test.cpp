/** @file transport_contract_test.cpp The request's defaults and the second verb's contract: the body ceiling a request
    starts with, the address refusal it does not, and a transport that cannot GET refusing rather than sending a POST */

#include "http/http_transport.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <utility>

namespace aw::smlq_sfw::infra::http {

namespace {

/* A transport given only the first verb, as every fake in the tree was before `get` existed. */
class PostOnlyTransport final : public IHttpTransport {
public:
    int posts = 0;

    std::expected<HttpResponse, core::Error> post(HttpRequest request) override {
        ++posts;
        return HttpResponse{200, std::move(request.body), {}};
    }
};

} // namespace

/* Pins docs/LLM.md § The transport, "the response body is capped at 1 MiB after transparent decompression": the
   ceiling is a field of the request, so it is the default every caller keeps, and only a request that expects a
   document names a larger one. The same paragraph's "a request that asks for it refuses a non-public address at
   connect": off is the default, because the operator-named hosts are private on purpose, and the refusal's message
   is the one fixed string — the only way a caller tells it from libcurl's own "Couldn't connect". */
TEST_CASE("http: a request starts at the transport's body ceiling and does not refuse addresses", "[http]") {
    const HttpRequest request;
    REQUIRE(kMaxResponseBodyBytes == std::size_t{1} << 20);
    REQUIRE(request.max_body_bytes == kMaxResponseBodyBytes);
    REQUIRE_FALSE(request.refuse_non_public_addresses);
    REQUIRE(kNonPublicAddress == "a non-public address");
}

TEST_CASE("http: a transport that cannot GET refuses the call and never sends a POST", "[http]") {
    PostOnlyTransport transport;
    HttpRequest request;
    request.url = "http://server/history/1";
    request.trace_id = "0123456789abcdef";
    const auto answer = transport.get(std::move(request));
    REQUIRE(!answer);
    REQUIRE(answer.error().code == core::ErrorCode::http_unavailable);
    REQUIRE(answer.error().trace_id == "0123456789abcdef");
    REQUIRE(transport.posts == 0);
}

} // namespace aw::smlq_sfw::infra::http
