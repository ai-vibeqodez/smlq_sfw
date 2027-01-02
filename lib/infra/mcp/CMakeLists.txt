# The MCP client behind core::IMcpClient (docs/DOMAIN_BOUNDARIES.md § The tool contract crosses as a query): the
# JSON-RPC 2.0 codec, the HTTP exchange over the shared transport, the stdio transport over a child process, and the
# per-server initialize/list/call sequence with its one request thread per server. It reports through telemetry, wipes its
# copy of a server's headers and env values at destruction, and leaves the process through infra/http or
# platform::ChildProcess.
aw_smlq_sfw__add_domain(mcp
    SOURCES
        src/http/exchange.cpp
        src/http/http_server_transport.cpp
        src/json_rpc/codec.cpp
        src/mcp_client.cpp
        src/stdio/stdio_transport.cpp
    TEST_SOURCES
        tests/mcp_client_test.cpp
        tests/mcp_failures_test.cpp
        tests/mcp_stdio_test.cpp
    DEPS
        smlq_sfw::core
        smlq_sfw::platform
        nlohmann_json::nlohmann_json
        fmt::fmt
    PRIVATE_DEPS
        smlq_sfw::telemetry
        smlq_sfw::http
        smlq_sfw::build_info
)

# A configured server's answer is untrusted: a malformed JSON or event-stream body must be a protocol error, never an
# exception or a bad read. The target exists only under SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see
# docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(mcp codec
    SOURCE tests/fuzz/mcp_codec_fuzz.cpp
    CORPUS tests/fuzz/corpus/mcp_codec
)
