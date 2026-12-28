aw_smlq_sfw__add_domain(platform
    SOURCES
        src/secret_string.cpp
    PLATFORM_SOURCES
        signal
        console_utf8
        process
        child_process
        console_line
        terminal_echo
        private_dir
        file_mode
        env
        fd_stream
        local_time
        wipe_memory
        file_watch
        tcp_stream
    TEST_SOURCES
        tests/platform_test.cpp
)

if(WIN32)
    # GetNamedSecurityInfoW, SetNamedSecurityInfoW and the ACL builders are advapi32's; the private link is
    # forwarded to whatever links platform, so the test binary that reads the DACL back resolves them too.
    target_link_libraries(platform PRIVATE advapi32)
    # The sockets of tcp_stream's Win32 half are ws2_32's: WSAStartup, socket, connect, send and recv.
    target_link_libraries(platform PRIVATE ws2_32)
    # windows.h defines min and max as object-like macros unless NOMINMAX is set, and a macro named max turns
    # numeric_limits<int>::max() into a syntax error. Every Win32 source here takes windows.h, so the guard is set
    # once for the target rather than written as (std::max)(...) at each call.
    target_compile_definitions(platform PRIVATE NOMINMAX)
endif()

if(BUILD_TESTING AND NOT WIN32)
    # Helpers backed by poll()/posix_spawnp() are fail-closed stubs on Win32; their real behaviour is asserted here.
    # So are the 0600 mode bits of file_mode, which the Win32 half answers "not supported" instead of setting.
    target_sources(platform_tests PRIVATE tests/posix_test.cpp tests/child_process_test.cpp tests/file_mode_test.cpp)
elseif(BUILD_TESTING)
    # The Win32 run_command (CreateProcessW) is asserted here with programs every Windows image has.
    target_sources(platform_tests PRIVATE tests/win32_test.cpp)
endif()
