/** @file response_headers_test.cpp ResponseHeaders reads only Location and Content-Type, by name without regard to
    case, trims their values and ignores every other line */

#include "response_headers.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::http {

TEST_CASE("http: the response header parser keeps Location and Content-Type and ignores the rest", "[http]") {
    ResponseHeaders headers;
    read_response_header("Location: https://example.com/next\r\n", headers);
    read_response_header("Content-Type: application/json; charset=utf-8\r\n", headers);
    CHECK(headers.location == "https://example.com/next");
    CHECK(headers.content_type == "application/json; charset=utf-8");

    /* HTTP names are case-insensitive, and the spaces around a value are not part of it. */
    ResponseHeaders other;
    read_response_header("content-type:  text/event-stream \r\n", other);
    read_response_header("locATion:\t/moved\n", other);
    CHECK(other.content_type == "text/event-stream");
    CHECK(other.location == "/moved");

    /* Another header, a folded continuation and a line with no colon change nothing. */
    ResponseHeaders untouched;
    read_response_header("Cache-Control: no-store\r\n", untouched);
    read_response_header("  continued\r\n", untouched);
    read_response_header("no colon here\r\n", untouched);
    read_response_header("Content-Type:\r\n", untouched);
    CHECK(untouched.location.empty());
    CHECK(untouched.content_type.empty());

    /* A later block replaces an earlier one: only the last header block is the answer's. */
    read_response_header("Content-Type: text/plain\r\n", headers);
    CHECK(headers.content_type == "text/plain");
}

} // namespace aw::smlq_sfw::infra::http
