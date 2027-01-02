/** @file web_html_fuzz.cpp libFuzzer over the page scan: a public site's HTML is untrusted bytes, and every page must
    come back as a document or a refusal, never as an exception or an unchecked read */

#include "html_text.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace core = aw::smlq_sfw::core;
namespace web = aw::smlq_sfw::infra::web;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char*>(data), size};
    (void)web::extract_html(text);
    (void)web::html_to_text(text);
    (void)web::cut_code_points(text, core::web::kMaxWebContentChars);
    return 0;
}
