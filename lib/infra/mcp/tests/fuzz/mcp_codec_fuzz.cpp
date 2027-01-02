/** @file mcp_codec_fuzz.cpp libFuzzer over the MCP JSON-RPC codec: a configured server's answer — a JSON body, an
    event-stream body and its Content-Type — is untrusted bytes, and each must come back as a value or a protocol
    error, never as an exception or an unchecked read */

#include "json_rpc/codec.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mcp = aw::smlq_sfw::infra::mcp;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text{reinterpret_cast<const char*>(data), size};
    /* 7 is the id of the request the reader waits for: an answer carrying another id is refused before its result is
       read, so every seed that is an answer carries this one. */
    const auto json = mcp::parse_json_result(text, 7);
    const auto stream = mcp::parse_sse_result(text, 7);
    (void)mcp::media_type(text);
    /* A result either reader answers goes through both shapes a result can have: tools/list and tools/call. */
    for (const auto* result : {&json, &stream}) {
        if (!*result) continue;
        (void)mcp::parse_tool_list(**result);
        (void)mcp::parse_tool_result(**result);
    }
    return 0;
}
