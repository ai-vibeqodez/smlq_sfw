/** @file telegram_text_fuzz.cpp libFuzzer over the text decoders a config carries: addresses, a proxy link and its
    two credentials, a database key with the shape check that admits it, and a log level */

#include "core/config.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace core = aw::smlq_sfw::core;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char*>(data), size};
    (void)core::Endpoint::parse(text);
    (void)core::MetricsBind::parse(text);
    (void)core::TcpEndpoint::parse(text);
    (void)core::parse_proxy_link(text);
    (void)core::parse_tdlib_db_key(text);
    (void)core::is_tdlib_db_key_hex(text);
    (void)core::parse_log_level(text);
    return 0;
}
