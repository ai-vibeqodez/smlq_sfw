/** @file response_headers.cpp The header-line parser: `Location:` and `Content-Type:` by name, their values trimmed;
    every other line ignored */

#include "response_headers.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

namespace aw::smlq_sfw::infra::http {

namespace {

[[nodiscard]] bool equals_ignore_case(std::string_view left, std::string_view right) {
    return left.size() == right.size() && std::ranges::equal(left, right, [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           });
}

} // namespace

void read_response_header(std::string_view line, ResponseHeaders& headers) {
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) return;
    const auto name = line.substr(0, colon);
    std::string* field = nullptr;
    if (equals_ignore_case(name, "location")) {
        field = &headers.location;
    } else if (equals_ignore_case(name, "content-type")) {
        field = &headers.content_type;
    } else {
        return;
    }
    const auto value = line.substr(colon + 1);
    const auto start = value.find_first_not_of(" \t");
    const auto end = value.find_last_not_of("\r\n \t");
    *field = start != std::string_view::npos && end != std::string_view::npos
                 ? std::string{value.substr(start, end - start + 1)}
                 : std::string{};
}

} // namespace aw::smlq_sfw::infra::http
