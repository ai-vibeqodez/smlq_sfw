# The e2e harness: built only under BUILD_TESTING and only by `make e2e` (EXCLUDE_FROM_ALL), so neither `make test`
# nor the gate's tests build or run it. The gate's lint does build it, in its own tree, because every source under
# app/ is linted: its three targets are in LINT_TARGETS (mk/quality.mk). Nothing here is installed. The support
# library carries the test channel and the graph rig; the test binary is the one `scripts/e2e.py` invokes.
add_library(smlq_sfw_e2e_support STATIC EXCLUDE_FROM_ALL
    channel_rig.cpp
    graph_rig.cpp
    scripted_td_client.cpp
    process_channel.cpp
)
aw_smlq_sfw__warn(smlq_sfw_e2e_support)

# The fakes live in the domains' tests/ trees and pull TDLib in through the private client seam; the app's own test
# support (test_env.hpp) supplies the scratch database. Only this test target sees those include paths.
target_include_directories(smlq_sfw_e2e_support
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${PROJECT_SOURCE_DIR}/app/tests"
        "${PROJECT_SOURCE_DIR}/app/src"
        "${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/src"
        "${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/tests"
        "${PROJECT_SOURCE_DIR}/lib/domains"
        "${PROJECT_SOURCE_DIR}/lib/domains/brain/src"
        "${PROJECT_SOURCE_DIR}/lib/domains/brain/tests"
        "${PROJECT_SOURCE_DIR}/lib/infra/comfy/src"
        "${PROJECT_SOURCE_DIR}/lib/infra/comfy/tests"
        "${PROJECT_SOURCE_DIR}/lib/infra/speech/include"
        "${PROJECT_SOURCE_DIR}/lib/infra/speech/src"
        "${PROJECT_SOURCE_DIR}/lib/infra/speech/tests"
        "${PROJECT_SOURCE_DIR}/lib/infra/web/include"
        "${PROJECT_SOURCE_DIR}/lib/infra/web/src"
        "${PROJECT_SOURCE_DIR}/lib/infra/web/tests"
        "${PROJECT_SOURCE_DIR}/lib/domains/tools/tests"
)

target_link_libraries(smlq_sfw_e2e_support
    PUBLIC
        ${PROJECT_NAME}_app
        ${PROJECT_NAME}::channel_tg
        ${PROJECT_NAME}::telemetry
        ${PROJECT_NAME}::storage
        ${PROJECT_NAME}::platform
        ${PROJECT_NAME}::qr
        ${PROJECT_NAME}::build_info
        ${PROJECT_NAME}::speech
        ${PROJECT_NAME}::tools
        ${PROJECT_NAME}::web
        Td::TdStatic
        fmt::fmt
        nlohmann_json::nlohmann_json
        aw::aw_tpl
        aw::aw_tobus
)

add_executable(${PROJECT_NAME}_e2e_tests EXCLUDE_FROM_ALL
    access_test.cpp
    attitude_test.cpp
    channel_test.cpp
    inbound_filter_test.cpp
    inbound_groups_test.cpp
    memory_test.cpp
    photo_test.cpp
    rate_test.cpp
    # The lane, proactive and deferred cases already have their production-shape rigs in the domain's tests; the
    # e2e binary compiles them with their E2E tags rather than duplicating those rigs here.
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_lane_order.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_lane_limits.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_proactive.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_proactive_turn.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_deferred.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_deferred_tick.cpp
    # The memory cases with their existing production-shape rigs.
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_llm.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_live_reply.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_seeing.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_prompt.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_prompt_web.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_facts.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/brain/tests/test_facts_prompt.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_memory_writer.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_backup.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_retention.cpp
    # The picture cases over the production ComfyUI client and its scripted transport (docs/e2e/photos.md).
    ${PROJECT_SOURCE_DIR}/lib/infra/comfy/tests/comfy_test.cpp
    ${PROJECT_SOURCE_DIR}/lib/infra/comfy/tests/comfy_caps_test.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/tests/test_outbound_policy.cpp
    # The photo delivery cases over the production channel and the fake TDLib client (docs/e2e/photos.md).
    ${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/tests/test_outbound_photo.cpp
    # The voice cases (docs/e2e/voice.md): the tool over the production executor and a scripted synthesizer,
    # the delivery over the production channel and the fake TDLib client, and the Wyoming client over a scripted
    # connection.
    ${PROJECT_SOURCE_DIR}/lib/domains/tools/tests/test_record_audio.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/tests/test_outbound_voice.cpp
    ${PROJECT_SOURCE_DIR}/lib/infra/speech/tests/tts_test.cpp
    # The web cases (docs/e2e/web.md): the source over the production extractor and a scripted transport, and the
    # poll over a scripted source, the real store and a hand-set clock.
    ${PROJECT_SOURCE_DIR}/lib/infra/web/tests/web_content_source_test.cpp
    ${PROJECT_SOURCE_DIR}/lib/infra/web/tests/html_text_test.cpp
    ${PROJECT_SOURCE_DIR}/lib/infra/web/tests/web_url_test.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_web_ingest.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_web_chunks.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/tests/test_connection.cpp
    ${PROJECT_SOURCE_DIR}/lib/infra/telemetry/tests/telemetry_test.cpp
    ${PROJECT_SOURCE_DIR}/lib/domains/channel_tg/tests/test_receive_boundary.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/app_test.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_import_history.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_management_turn.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_approve_personality.cpp
    ${PROJECT_SOURCE_DIR}/app/tests/test_traces.cpp
)
aw_smlq_sfw__warn(${PROJECT_NAME}_e2e_tests)
# The cases read the run's database directly, the way the storage domain's tests do, so the tests see SQLite's headers
# too: storage links SQLite private, and on Windows its header is not in the system include path.
target_link_libraries(${PROJECT_NAME}_e2e_tests
    PRIVATE
        smlq_sfw_e2e_support
        ${PROJECT_NAME}::comfy
        SQLite::SQLite3
        Catch2::Catch2WithMain
)

# The process harness: the production app's own bootstrap with the scripted channel. Not installed and not run by the
# gate; `make e2e` builds it and the runner starts it with its own config and scenario.
add_executable(${PROJECT_NAME}_e2e_app EXCLUDE_FROM_ALL
    app_main.cpp
)
aw_smlq_sfw__warn(${PROJECT_NAME}_e2e_app)
target_link_libraries(${PROJECT_NAME}_e2e_app
    PRIVATE
        smlq_sfw_e2e_support
        ${PROJECT_NAME}_app
)
