aw_smlq_sfw__add_domain(http
    SOURCES
        src/http_transport.cpp
        src/response_headers.cpp
        src/sse_reader.cpp
    TEST_SOURCES
        tests/public_address_test.cpp
        tests/response_body_cap_test.cpp
        tests/response_headers_test.cpp
        tests/sse_reader_test.cpp
        tests/stream_deadline_test.cpp
        tests/transport_contract_test.cpp
    DEPS
        smlq_sfw::core
        fmt::fmt
        aw::aw_tpl
    PRIVATE_DEPS
        smlq_sfw::telemetry
        CURL::libcurl
)

if(BUILD_TESTING AND NOT WIN32)
    # The refusal at connect is proven against a real loopback listener over a POSIX socket; no Winsock twin exists
    # (one could not be verified without a Windows test run that types into it), so the Windows build pins the
    # decision itself in public_address_test.cpp and runs the transport without this wiring case.
    target_sources(http_tests PRIVATE tests/opensocket_test.cpp)
endif()
