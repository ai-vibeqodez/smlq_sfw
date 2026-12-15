aw_smlq_sfw__add_domain(tools
    SOURCES
        src/executor/tool_executor.cpp
        src/providers/list_chats.cpp
        src/providers/mcp_provider.cpp
        src/providers/management_specs.cpp
        src/providers/management_tools.cpp
        src/providers/react_with_emoji.cpp
        src/providers/remember_note.cpp
        src/providers/search_chats.cpp
        src/providers/search_messages.cpp
        src/providers/search_notes.cpp
        src/providers/photo_prompt.cpp
        src/providers/record_audio.cpp
        src/providers/take_photo.cpp
        src/providers/tool_json.cpp
        src/providers/view_messages_around.cpp
        src/registry/tool_registry.cpp
        src/validate/arguments.cpp
        src/validate/scope.cpp
    TEST_SOURCES
        tests/test_channel_tools.cpp
        tests/test_executor.cpp
        tests/test_management_tools.cpp
        tests/test_mcp_catalog.cpp
        tests/test_mcp_tools.cpp
        tests/test_notes_tools.cpp
        tests/test_record_audio.cpp
        tests/test_take_photo.cpp
    DEPS
        smlq_sfw::core
        aw::aw_tobus
        aw::aw_tpl
        fmt::fmt
    PRIVATE_DEPS
        smlq_sfw::telemetry
        nlohmann_json::nlohmann_json
)

# The private src/ tree is a ladder, and the list below is the order: a provider may register itself through the
# registry, the argument gate may read a spec, and the executor — the one file that dispatches — composes all three.
# The check reads the tree on every build that reaches the library, so a provider that reached up into the executor
# fails here (ARCHITECTURE § Domain Boundaries). A later phase's provider area is a new directory inserted before
# executor/.
set(TOOLS_SRC_LAYERS registry validate providers executor)
add_custom_target(tools_src_ladder
    COMMAND ${CMAKE_COMMAND} "-DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src" "-DMODULE=tools"
            "-DLAYERS=${TOOLS_SRC_LAYERS}"
            -P "${PROJECT_SOURCE_DIR}/cmake/aw_smlq_sfw__check_src_ladder.cmake"
    COMMENT "Checking tools's src ladder"
    VERBATIM
)
add_dependencies(tools tools_src_ladder)
