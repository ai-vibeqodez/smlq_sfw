cmake_minimum_required(VERSION 4.3)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" PROJECT_VERSION)
string(STRIP "${PROJECT_VERSION}" PROJECT_VERSION)

project(smlq_sfw VERSION ${PROJECT_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# No first-party C++ modules: without this CMake runs a dependency scan on every TU and doubles compile time.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Warnings are errors on every target by default: a diagnostic that scrolls past in one build fails the next one,
# exactly as CI refuses it. -DSMLQ_WARNINGS_AS_ERRORS=OFF is the only opt-out, for a half-finished edit; a build
# directory keeps whatever value it was first configured with, so the flag has to be passed again to change it.
option(SMLQ_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
if(SMLQ_WARNINGS_AS_ERRORS)
    # Initialises COMPILE_WARNING_AS_ERROR on every target defined afterwards: -Werror on GCC/Clang, /WX on MSVC.
    set(CMAKE_COMPILE_WARNING_AS_ERROR ON)
endif()

# The libFuzzer targets live in each module's tests/fuzz/ and are configured only under this option, so the normal
# presets never see them. They need Clang's fuzzer runtime; clang-22-libstdcxx-fuzz is the preset that turns this on and
# adds the matching -fsanitize flags. Option, not preset name, so a direct `cmake -DSMLQ_FUZZ=ON` works too.
option(SMLQ_FUZZ "Build the libFuzzer targets (Clang only; see docs/FUZZING.md)" OFF)
if(SMLQ_FUZZ AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "smlq_sfw: SMLQ_FUZZ needs Clang's libFuzzer; configure with the clang-22-libstdcxx-fuzz preset")
endif()

# GNU ld needs minutes per TDLib-linked binary, lld under a second. Debug only: release artifacts keep their linker.
# GCC finds ld.lld only through -B.
find_program(SMLQ_SFW_LLD ld.lld HINTS /usr/lib/llvm-22/bin)
if(SMLQ_SFW_LLD AND NOT MSVC)
    cmake_path(GET SMLQ_SFW_LLD PARENT_PATH SMLQ_SFW_LLD_DIR)
    add_link_options("$<$<CONFIG:Debug>:-fuse-ld=lld>" "$<$<CONFIG:Debug>:-B${SMLQ_SFW_LLD_DIR}>")
elseif(NOT MSVC)
    message(WARNING "ld.lld not found: Debug links fall back to the default linker (minutes per TDLib binary)")
endif()

# Ninja does not know clang-tidy reads .clang-tidy. Putting its hash on the command line re-lints every TU when it changes.
if(CMAKE_CXX_CLANG_TIDY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/.clang-tidy")
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/.clang-tidy" SMLQ_SFW_TIDY_HASH)
    add_compile_definitions(SMLQ_SFW_CLANG_TIDY_CONFIG=${SMLQ_SFW_TIDY_HASH})
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(CTest)
include(GNUInstallDirs)
include(aw_smlq_sfw__add_domain)

find_package(aw_tpl REQUIRED)
find_package(aw_tobus REQUIRED)
find_package(Td CONFIG REQUIRED)
find_package(fmt REQUIRED)
find_package(spdlog REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(prometheus-cpp REQUIRED)
# The HTTP server behind the metrics and readiness pages: a direct requirement because infra/telemetry names its
# types, not only prometheus-cpp's pull component. Conan's recipe for it declares its two components without an
# include directory, so CMakeDeps leaves the target without one — find_path takes the one the package holds, from
# the toolchain's CMAKE_INCLUDE_PATH, which lists every dependency's include/.
find_package(civetweb CONFIG REQUIRED)
find_path(CIVETWEB_INCLUDE_DIR NAMES CivetServer.h civetweb.h REQUIRED)
find_package(ctre REQUIRED)
find_package(CURL REQUIRED)
find_package(SQLite3 REQUIRED)
# The OGG/Opus encoder behind core::media::ITTSClient (infra/speech): the ConanCenter names of libopus and libogg.
find_package(Opus REQUIRED)
find_package(Ogg REQUIRED)
if(BUILD_TESTING)
    find_package(Catch2 REQUIRED)
    include(Catch)
endif()

# The build's identity — smlq_sfw/build_info.hpp, reached through smlq_sfw::build_info — is what `--version`, the
# start-up record and TDLib's application_version_ name the build by. It is written when CMake configures, and CMake
# configures again whenever git's HEAD or index changes (CMAKE_CONFIGURE_DEPENDS, checked at the start of every
# `cmake --build`), so the revision follows every commit, `git add` and branch switch without a hand-run reconfigure.
# The earlier design wrote it from an always-run build target and was one build stale: Ninja decides which includers
# are dirty before such a target rewrites its output, so a commit that touched nothing else linked `--version` with
# the previous revision. The one gap left: a plain edit that no git command follows does not reconfigure, so a
# development build may print a clean revision for a dirty tree until the next commit.
find_package(Git QUIET)
if(CMAKE_BUILD_TYPE)
    set(SMLQ_SFW_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
else()
    set(SMLQ_SFW_BUILD_TYPE "Unspecified")
endif()
set(SMLQ_SFW_BUILD_INFO_ARGS
    "-DSMLQ_SFW_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DSMLQ_SFW_GENERATED_DIR=${CMAKE_BINARY_DIR}/generated"
    "-DSMLQ_SFW_GIT=${GIT_EXECUTABLE}"
    "-DSMLQ_SFW_VERSION=${PROJECT_VERSION}"
    "-DSMLQ_SFW_BUILD_TYPE=${SMLQ_SFW_BUILD_TYPE}"
    "-DSMLQ_SFW_COMPILER_ID=${CMAKE_CXX_COMPILER_ID}"
    "-DSMLQ_SFW_COMPILER_VERSION=${CMAKE_CXX_COMPILER_VERSION}"
    "-DSMLQ_SFW_SYSTEM_NAME=${CMAKE_SYSTEM_NAME}"
    "-DSMLQ_SFW_SYSTEM_PROCESSOR=${CMAKE_SYSTEM_PROCESSOR}"
)
execute_process(COMMAND ${CMAKE_COMMAND} ${SMLQ_SFW_BUILD_INFO_ARGS}
                        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/aw_smlq_sfw__build_info.cmake"
                COMMAND_ERROR_IS_FATAL ANY)
foreach(git_file IN ITEMS .git/HEAD .git/index)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${git_file}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                     "${CMAKE_CURRENT_SOURCE_DIR}/${git_file}")
    endif()
endforeach()
add_library(smlq_sfw_build_info INTERFACE)
add_library(${PROJECT_NAME}::build_info ALIAS smlq_sfw_build_info)
target_include_directories(smlq_sfw_build_info INTERFACE "${CMAKE_BINARY_DIR}/generated")

add_subdirectory(lib/core)
add_subdirectory(lib/shared/platform)
add_subdirectory(lib/shared/qr)
add_subdirectory(lib/shared/sha256)
add_subdirectory(lib/infra/telemetry)
add_subdirectory(lib/infra/comfy)
add_subdirectory(lib/infra/http)
add_subdirectory(lib/infra/llm)
add_subdirectory(lib/infra/speech)
add_subdirectory(lib/infra/storage)
add_subdirectory(lib/infra/web)
add_subdirectory(lib/infra/character_spec)
add_subdirectory(lib/infra/mcp)
add_subdirectory(lib/domains/channel_tg)
add_subdirectory(lib/domains/brain)
add_subdirectory(lib/domains/tools)
add_subdirectory(app)

# Every fuzz target registered along the way, as one manifest `make fuzz` reads: the fuzz executable, its seed corpus
# and its input cap, one line each. No-op unless SMLQ_FUZZ is on.
aw_smlq_sfw__finalize_fuzz_targets()

# Every domain is registered now: refuse a cyclic or core-backwards graph before anything is built.
aw_smlq_sfw__check_domain_graph()
