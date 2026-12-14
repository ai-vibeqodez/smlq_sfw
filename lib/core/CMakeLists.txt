aw_smlq_sfw__add_domain(core
    SOURCES
        src/config/address.cpp
        src/config/brain.cpp
        src/config/config.cpp
        src/config/facts.cpp
        src/config/image.cpp
        src/config/json_support.cpp
        src/config/llm.cpp
        src/config/logging.cpp
        src/config/mcp.cpp
        src/config/media.cpp
        src/config/presence.cpp
        src/config/proactive.cpp
        src/config/quiet_hours.cpp
        src/config/storage.cpp
        src/config/telegram.cpp
        src/config/voice.cpp
        src/config/web.cpp
        src/error.cpp
        src/web/web_url.cpp
    TEST_SOURCES
        tests/config_extends_test.cpp
        tests/config_image_test.cpp
        tests/config_llm_test.cpp
        tests/config_mcp_test.cpp
        tests/config_test.cpp
        tests/config_media_test.cpp
        tests/config_validation_test.cpp
        tests/config_voice_test.cpp
        tests/config_web_test.cpp
        tests/core_test.cpp
        tests/llm_client_test.cpp
        tests/test_trace_id.cpp
    DEPS
        aw::aw_tpl
        nlohmann_json::nlohmann_json
        fmt::fmt
        ctre::ctre
)

# The untrusted text each of these parses: a config file a user edits and a proxy link pasted from Telegram. The
# targets exist only under SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(core config
    SOURCE tests/fuzz/config_fuzz.cpp
    CORPUS tests/fuzz/corpus/config
)
aw_smlq_sfw__add_fuzz_target(core telegram_text
    SOURCE tests/fuzz/telegram_text_fuzz.cpp
    CORPUS tests/fuzz/corpus/telegram_text
)

if(BUILD_TESTING)
    # The tracked config templates (app/config.base.json and the per-mode .example files) are the user-facing contract; the
    # tests read the real files so they cannot drift from validate_config() or from each other.
    get_filename_component(SMLQ_SFW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    target_compile_definitions(core_tests PRIVATE SMLQ_SFW_ROOT="${SMLQ_SFW_ROOT}")
endif()
