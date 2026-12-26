/** @file web_url.hpp WebUrl — the address of a document on the public web, validated by construction: `https` only, a
    public host, an optional port, no userinfo, no whitespace or control byte, no fragment */

#ifndef CORE_WEB_WEB_URL_HPP
#define CORE_WEB_WEB_URL_HPP

#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace aw::smlq_sfw::core::web {

/* The one address rule of the Web phase, and the only way a request of this process reaches the public web. A
   configured feed, an address the model or the operator names, and every hop of a redirect are held to it before any
   request is made — so plain HTTP is never requested (it would carry the fetch, and whatever the page says, in the
   clear, and it is the redirect the source refuses), a password in a userinfo part never reaches a log line, a
   space or a newline in the text is not there to split the request line, and the host's own network is never asked
   whatever the scheme says: `localhost` in any case and an IPv4 literal outside the globally routable space — the
   loopback, the private, the link-local, the unspecified address — are refused. A name that is no literal but resolves
   to one of those passes here; the transport refuses the address at connect (docs/LLM.md § The transport). The path
   and the query are kept as written; a fragment is dropped, because a server never sees it and two addresses
   differing by one are one document. */
class WebUrl {
public:
    /* Holds the address when the text is one, and the rule it breaks otherwise — the rule alone, so each setting
       names itself and the text, which may carry a credential in its query, is never echoed. */
    [[nodiscard]] static std::expected<WebUrl, std::string> parse(std::string_view text);

    /* `scheme://host[:port]`: what a redirect relative to the site is resolved against, and all a log line names. */
    [[nodiscard]] std::string_view origin() const noexcept { return origin_; }
    [[nodiscard]] std::string_view host() const noexcept { return host_; }
    /* The address as requested: the origin, the path and the query, the scheme in lower case, no fragment. */
    [[nodiscard]] const std::string& str() const noexcept { return text_; }

    [[nodiscard]] friend bool operator==(const WebUrl& lhs, const WebUrl& rhs) = default;

private:
    WebUrl(std::string text, std::string origin, std::string host)
        : text_(std::move(text)),
          origin_(std::move(origin)),
          host_(std::move(host)) {}

    std::string text_;
    std::string origin_;
    std::string host_;
};

} // namespace aw::smlq_sfw::core::web

#endif // CORE_WEB_WEB_URL_HPP
