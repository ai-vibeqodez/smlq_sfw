# The character brief behind core::ICharacterSpec (docs/LLM.md § Drawing: the character brief): the specification under
# tools/ComfyUI is read when CMake configures into a generated header, so the binary carries the text — no run opens a
# path and no setting names one. A checkout without the file fails the configure here: a bot built without its
# character is not built.
set(SMLQ_SFW_CHARACTER_SPEC "${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/ComfyUI/character_spec.md")
if(NOT EXISTS "${SMLQ_SFW_CHARACTER_SPEC}")
    message(FATAL_ERROR "smlq_sfw: character_spec: ${SMLQ_SFW_CHARACTER_SPEC} is missing; it is built into the binary")
endif()
# configure_file follows its template alone: without this an edit to the specification would not reach the binary
# until something else made CMake configure again.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SMLQ_SFW_CHARACTER_SPEC}")
file(READ "${SMLQ_SFW_CHARACTER_SPEC}" SMLQ_SFW_CHARACTER_SPEC_TEXT)
# The text lands inside a raw string literal, and this is the one byte sequence that would end it early — in a
# generated file, as a compile error far from the line that holds it.
string(FIND "${SMLQ_SFW_CHARACTER_SPEC_TEXT}" ")smlq_spec\"" SMLQ_SFW_CHARACTER_SPEC_TERMINATOR)
if(NOT SMLQ_SFW_CHARACTER_SPEC_TERMINATOR EQUAL -1)
    message(FATAL_ERROR "smlq_sfw: character_spec: ${SMLQ_SFW_CHARACTER_SPEC} contains the raw string terminator "
                        "\")smlq_spec\"\", which the generated header cannot hold")
endif()
configure_file(src/character_spec_text.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/character_spec/character_spec_text.hpp"
    @ONLY)

aw_smlq_sfw__add_domain(character_spec
    SOURCES
        src/character_spec.cpp
    TEST_SOURCES
        tests/character_spec_brief_test.cpp
        tests/character_spec_read_test.cpp
    DEPS
        smlq_sfw::core
    PRIVATE_DEPS
        smlq_sfw::telemetry
        fmt::fmt
)
target_include_directories(character_spec PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

if(MSVC)
    # cl reads a source with no byte order mark in the ANSI code page and rewrites the bytes that page cannot
    # represent — and the specification's Russian carries such bytes. The embedded text is UTF-8, so the targets that
    # compile it, the specification or its wording read the file as it is written.
    target_compile_options(character_spec PRIVATE /utf-8)
    if(BUILD_TESTING)
        target_compile_options(character_spec_tests PRIVATE /utf-8)
    endif()
endif()
