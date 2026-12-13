aw_smlq_sfw__add_domain(telemetry
    SOURCES
        src/logger.cpp
        src/metrics.cpp
        src/metrics_image.cpp
        src/metrics_report.cpp
        src/metrics_tools.cpp
        src/metrics_management.cpp
        src/metrics_web.cpp
    TEST_SOURCES
        tests/telemetry_test.cpp
        tests/metrics_management_test.cpp
        tests/metrics_media_test.cpp
        tests/metrics_test.cpp
        tests/metrics_standing_test.cpp
    DEPS
        smlq_sfw::core
        spdlog::spdlog
        fmt::fmt
        prometheus-cpp::pull
    PRIVATE_DEPS
        smlq_sfw::platform
)

if(BUILD_TESTING AND NOT WIN32)
    # The HTTP server is driven over a POSIX socket client; no Winsock twin exists (one could not be verified
    # without a Windows test run that types into it), so the Windows build runs the portable cases only.
    target_sources(telemetry_tests PRIVATE tests/metrics_http_test.cpp)
endif()
