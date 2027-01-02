/** @file web_feed_fuzz.cpp libFuzzer over the feed scan: an RSS or Atom document is untrusted bytes from a public
    site, and every body must come back as its items or a refusal, never as an exception or an unchecked read */

#include "feed.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace web = aw::smlq_sfw::infra::web;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char*>(data), size};
    (void)web::parse_feed(text);
    return 0;
}
