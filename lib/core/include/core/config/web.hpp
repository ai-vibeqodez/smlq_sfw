/** @file web.hpp WebConfig — whether the bot reads the public web at all, the feeds it polls, how long one fetch may
    take, the largest body it reads and the window a document is remembered inside */

#ifndef CORE_CONFIG_WEB_HPP
#define CORE_CONFIG_WEB_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace aw::smlq_sfw::core {

/* What the web source and the store of the Web phase read (docs/EVENT_FLOW.md § A web document). `enabled` false is
   the documented "no web": the composition root builds no source, so nothing is fetched — a process that talks to
   third-party sites does so because the operator asked. */
struct WebConfig {
    bool enabled = false;
    /* The RSS and Atom feeds polled for documents, each a public HTTPS address (core::web::WebUrl's rule), checked by
       key whether or not web is enabled. The only addresses read as feeds: a feed is never discovered from a page. */
    std::vector<std::string> feeds;
    /* One fetch's whole time, redirects included, in seconds. A whole number >= 1; web's off switch is `enabled`,
       not a zero here. */
    std::uint32_t fetch_timeout_sec = 10;
    /* The largest body one fetch holds, in bytes, before any parsing: the transport stops reading past it and the
       page is refused whole. A whole number >= 1. */
    std::uint64_t max_body_bytes = std::uint64_t{1} << 20U;
    /* How long the store remembers a document's canonical address, in minutes: a fetch of the same address inside
       the window adds nothing. A whole number >= 1. */
    std::uint32_t dedup_minutes = 60;
};

} // namespace aw::smlq_sfw::core

#endif // CORE_CONFIG_WEB_HPP
