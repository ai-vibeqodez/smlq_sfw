aw_smlq_sfw__add_domain(brain
    SOURCES
        src/character/activity.cpp
        src/character/attitude_engine.cpp
        src/character/mood_delta.cpp
        src/character/mood_engine.cpp
        src/character/proactive_engine.cpp
        src/character/personality_engine.cpp
        src/character/redactor.cpp
        src/character/reply_style.cpp
        src/handlers/echo_handler.cpp
        src/handlers/turn_handler.cpp
        src/handlers/tracing_llm_client.cpp
        src/orchestrator/orchestrator.cpp
        src/prompt/budget_prompt_builder.cpp
        src/prompt/prompt_lines.cpp
        src/prompt/request_prefix.cpp
        src/prompt/token_budget.cpp
        src/prompt/untrusted_text.cpp
        src/tools/find_tools.cpp
        src/tools/tool_exposure.cpp
        src/tools/tool_index.cpp
        src/tools/tool_runner.cpp
        src/turn/deferred_scheduler.cpp
        src/turn/reply_chunks.cpp
        src/turn/turn_pipeline.cpp
        src/turn/turn_pipeline_confirmation.cpp
        src/turn/turn_pipeline_events.cpp
        src/turn/turn_pipeline_hearing.cpp
        src/turn/turn_pipeline_recall.cpp
        src/turn/turn_pipeline_reply.cpp
        src/turn/turn_pipeline_seeing.cpp
        src/turn/turn_pipeline_tails.cpp
    TEST_SOURCES
        tests/brain_test.cpp
        tests/test_deferred.cpp
        tests/test_deferred_tick.cpp
        tests/test_activity.cpp
        tests/test_orchestrator.cpp
        tests/test_lane_order.cpp
        tests/test_lane_limits.cpp
        tests/test_echo.cpp
        tests/test_llm.cpp
        tests/test_recall.cpp
        tests/test_live_reply.cpp
        tests/test_mood.cpp
        tests/test_attitude.cpp
        tests/test_attitude_engine.cpp
        tests/test_mood_delta.cpp
        tests/test_facts.cpp
        tests/test_facts_prompt.cpp
        tests/test_hearing.cpp
        tests/test_prompt.cpp
        tests/test_prompt_fence.cpp
        tests/test_prompt_media.cpp
        tests/test_prompt_mood.cpp
        tests/test_prompt_web.cpp
        tests/test_personality.cpp
        tests/test_personality_prompt.cpp
        tests/test_proactive.cpp
        tests/test_proactive_turn.cpp
        tests/test_turn.cpp
        tests/test_reply_style.cpp
        tests/test_scope.cpp
        tests/test_seeing.cpp
        tests/test_tool_index.cpp
        tests/test_tools.cpp
        tests/test_management_turn.cpp
        tests/test_tracing.cpp
        tests/test_reply_chunks.cpp
    DEPS
        smlq_sfw::core
        smlq_sfw::platform
        aw::aw_tobus
        aw::aw_tpl
        nlohmann_json::nlohmann_json
        fmt::fmt
    PRIVATE_DEPS
        smlq_sfw::telemetry
)

# The prompt budget's cuts sit on UTF-8 boundaries; the target exists only under SMLQ_FUZZ (the
# clang-22-libstdcxx-fuzz preset); see docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(brain token_budget
    SOURCE tests/fuzz/token_budget_fuzz.cpp
    CORPUS tests/fuzz/corpus/token_budget
)

# The private src/ tree is a ladder, and the list below is the order: a file includes its own directory and the
# earlier ones only, so a handler can never reach into the factory that composes it, and the factory can compose the
# prompt. The include is the edge and the check reads the tree on every build that reaches the library
# (ARCHITECTURE § Domain Boundaries). A phase's new area is a new directory inserted before handlers/.
set(BRAIN_SRC_LAYERS character prompt tools turn handlers orchestrator)
add_custom_target(brain_src_ladder
    COMMAND ${CMAKE_COMMAND} "-DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src" "-DMODULE=brain"
            "-DLAYERS=${BRAIN_SRC_LAYERS}"
            -P "${PROJECT_SOURCE_DIR}/cmake/aw_smlq_sfw__check_src_ladder.cmake"
    COMMENT "Checking brain's src ladder"
    VERBATIM
)
add_dependencies(brain brain_src_ladder)
