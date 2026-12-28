aw_smlq_sfw__add_domain(telemetry
    SOURCES
        src/logger.cpp
        src/metrics.cpp
        src/metrics_server.cpp
        src/metrics_image.cpp
        src/metrics_provider.cpp
        src/metrics_report.cpp
        src/metrics_tools.cpp
        src/metrics_management.cpp
        src/metrics_mcp.cpp
        src/metrics_web.cpp
        src/metrics_rerank.cpp
        src/metrics_release.cpp
    TEST_SOURCES
        tests/telemetry_test.cpp
        tests/metrics_management_test.cpp
        tests/metrics_mcp_test.cpp
        tests/metrics_media_test.cpp
        tests/metrics_provider_test.cpp
        tests/metrics_recall_test.cpp
        tests/metrics_test.cpp
        tests/metrics_standing_test.cpp
        tests/metrics_release_test.cpp
    DEPS
        smlq_sfw::core
        spdlog::spdlog
        fmt::fmt
        prometheus-cpp::pull
        civetweb::civetweb-cpp
    PRIVATE_DEPS
        smlq_sfw::platform
)

# civetweb's Conan package carries no include directory on its target (the root says why), so the one find_path
# found is attached here. It is a system include: the warning set this repository builds with is not the
# third-party header's to satisfy.
target_include_directories(telemetry SYSTEM PRIVATE "${CIVETWEB_INCLUDE_DIR}")

if(BUILD_TESTING AND NOT WIN32)
    # Two files are compiled only where the POSIX half of lib/platform is built. The HTTP server is driven over a
    # POSIX socket client; no Winsock twin exists (one could not be verified without a Windows test run that types
    # into it). The log file's mode bits are read through file_is_owner_only(), which the Win32 half answers "not
    # supported". The Windows build runs the portable cases only.
    target_sources(telemetry_tests PRIVATE tests/metrics_http_test.cpp tests/logger_file_test.cpp)
endif()
