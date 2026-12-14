# The MCP client behind core::IMcpClient (docs/DOMAIN_BOUNDARIES.md § The tool contract crosses as a query): the
# JSON-RPC 2.0 codec, the HTTP exchange over the shared transport, and the per-server initialize/list/call sequence
# with its one worker thread. It reports through telemetry, wipes its copy of a server's headers at destruction, and
# leaves the process through infra/http.
aw_smlq_sfw__add_domain(mcp
    SOURCES
        src/http/exchange.cpp
        src/json_rpc/codec.cpp
        src/mcp_client.cpp
    TEST_SOURCES
        tests/mcp_client_test.cpp
        tests/mcp_failures_test.cpp
    DEPS
        smlq_sfw::core
        nlohmann_json::nlohmann_json
        fmt::fmt
    PRIVATE_DEPS
        smlq_sfw::telemetry
        smlq_sfw::http
        smlq_sfw::platform
        smlq_sfw::build_info
)
