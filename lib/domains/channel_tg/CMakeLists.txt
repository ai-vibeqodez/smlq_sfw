aw_smlq_sfw__add_domain(channel_tg
    SOURCES
        src/td/td_client.cpp
        src/inbound/inbound_policy.cpp
        src/inbound/roster.cpp
        src/auth/auth_helpers.cpp
        src/auth/credential.cpp
        src/auth/prompt_thread.cpp
        src/outbound/outbound_policy.cpp
        src/outbound/outbound_photo.cpp
        src/outbound/outbound_text.cpp
        src/outbound/outbound_voice.cpp
        src/limits/outbound_limiter.cpp
        src/limits/sender_limiter.cpp
        src/limits/token_bucket.cpp
        src/requests/request_tracker.cpp
        src/management/confirmation_gate.cpp
        src/management/channel_management.cpp
        src/management/channel_management_messages.cpp
        src/management/channel_management_files.cpp
        src/management/channel_management_groups.cpp
        src/management/channel_management_moderation.cpp
        src/queries/chat_meta.cpp
        src/queries/channel_queries.cpp
        src/queries/pending_downloads.cpp
        src/queries/pending_queries.cpp
        src/channel/tg_channel.cpp
        src/channel/tg_channel_auth.cpp
        src/channel/tg_channel_client.cpp
        src/channel/tg_channel_factory.cpp
        src/channel/tg_channel_loop.cpp
        src/channel/tg_channel_media.cpp
        src/channel/tg_channel_queries.cpp
        src/channel/tg_channel_responses.cpp
        src/channel/tg_channel_traffic.cpp
        src/channel/tg_channel_voice.cpp
        src/channel/tg_channel_photo.cpp
    TEST_SOURCES
        tests/test_inbound_filter.cpp
        tests/test_inbound_media.cpp
        tests/test_inbound_policy.cpp
        tests/test_inbound_publish.cpp
        tests/test_auth.cpp
        tests/test_auth_prompt.cpp
        tests/test_limiters.cpp
        tests/test_outbound.cpp
        tests/test_outbound_photo.cpp
        tests/test_outbound_voice.cpp
        tests/test_outbound_policy.cpp
        tests/test_prompt_thread.cpp
        tests/test_ratelimit.cpp
        tests/test_roster.cpp
        tests/test_request_tracker.cpp
        tests/test_lifecycle.cpp
        tests/test_management.cpp
        tests/test_management_confirmation.cpp
        tests/test_management_contacts.cpp
        tests/test_management_profile.cpp
        tests/test_management_messages.cpp
        tests/test_management_files.cpp
        tests/test_management_groups.cpp
        tests/test_management_moderation.cpp
        tests/test_shutdown_race.cpp
        tests/test_receive_boundary.cpp
        tests/test_connection.cpp
        tests/test_queries.cpp
    DEPS
        smlq_sfw::core
        aw::aw_tpl
        aw::aw_tobus
        fmt::fmt
        ctre::ctre
    PRIVATE_DEPS
        smlq_sfw::qr
        smlq_sfw::telemetry
        smlq_sfw::platform
        smlq_sfw::build_info
        Td::TdStatic
)

# The 4096-unit split must never cut inside a code point; MAX_LEN lets the fuzzer grow past the boundary. The target
# exists only under SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(channel_tg outbound_text
    SOURCE tests/fuzz/outbound_text_fuzz.cpp
    CORPUS tests/fuzz/corpus/outbound_text
    MAX_LEN 8192
)

# The private src/ tree is a ladder, and the list below is the order: a file includes its own directory and the
# earlier ones only, so a policy can never reach into the channel class that composes it. The include is the edge and
# the check reads the tree on every build that reaches the library — a header-only edit needs no reconfigure for it to
# run (ARCHITECTURE § Domain Boundaries).
set(CHANNEL_TG_SRC_LAYERS td inbound auth outbound limits requests queries management channel)
add_custom_target(channel_tg_src_ladder
    COMMAND ${CMAKE_COMMAND} "-DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src" "-DMODULE=channel_tg"
            "-DLAYERS=${CHANNEL_TG_SRC_LAYERS}"
            -P "${PROJECT_SOURCE_DIR}/cmake/aw_smlq_sfw__check_src_ladder.cmake"
    COMMENT "Checking channel_tg's src ladder"
    VERBATIM
)
add_dependencies(channel_tg channel_tg_src_ladder)

if(BUILD_TESTING AND NOT WIN32)
    # The session directory's mode is a POSIX fact; the Win32 half restricts it through a DACL, asserted by platform's
    # own win32_test.cpp.
    target_sources(channel_tg_tests PRIVATE tests/posix_test.cpp)
endif()
