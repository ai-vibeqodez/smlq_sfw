/** @file response_headers.hpp ResponseHeaders — the two response headers a caller reads back (Location, Content-Type)
    and the line parser behind them */

#ifndef INFRA_HTTP_RESPONSE_HEADERS_HPP
#define INFRA_HTTP_RESPONSE_HEADERS_HPP

#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::http {

/* What one response's header block says: a redirect's target and the body's media type, both empty when the server
   sent none. The transport never follows a redirect and never interprets a body; a client that must know whether the
   body is JSON, an event stream or something else decides from this, never by hoping. */
struct ResponseHeaders {
    std::string location;
    std::string content_type;
};

/* One header line as libcurl hands it over, its end of line included: a `Location:` or `Content-Type:` line fills
   its field with the value trimmed, any other line (a folded continuation included) is ignored. The name is matched
   without regard to case, as HTTP names are. */
void read_response_header(std::string_view line, ResponseHeaders& headers);

} // namespace aw::smlq_sfw::infra::http

#endif // INFRA_HTTP_RESPONSE_HEADERS_HPP
