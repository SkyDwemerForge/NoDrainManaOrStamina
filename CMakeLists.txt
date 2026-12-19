cmake_minimum_required(VERSION 3.21)

project(RemoveVanillaDestructionMagicEffects VERSION 3.0 LANGUAGES CXX)

if(DEFINED ENV{SKYRIM_MODS_FOLDER} AND IS_DIRECTORY "$ENV{SKYRIM_MODS_FOLDER}")
    set(OUTPUT_FOLDER "$ENV{SKYRIM_MODS_FOLDER}/${PROJECT_NAME}")
endif()


set(BUILD_TESTS OFF CACHE BOOL "Build unit tests for CommonLibVR." FORCE)

add_subdirectory(
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/CommonLibVR-ng
    ${CMAKE_BINARY_DIR}/_deps/CommonLibVR-ng-build
)

get_target_property(COMMONLIB_SRC_DIR CommonLibSSE SOURCE_DIR)
include(${COMMONLIB_SRC_DIR}/cmake/CommonLibSSE.cmake)

include(cmake/CollectFiles.cmake)
include(cmake/headerlist.cmake)
include(cmake/sourcelist.cmake)

find_package(nlohmann_json CONFIG REQUIRED)

# Code shared by the plugin, the LLM worker and the unit tests. No game or llama.cpp dependency.
collect_project_files(rd_shared_sources "${CMAKE_CURRENT_SOURCE_DIR}/shared/src" "*.cpp")
collect_project_files(rd_shared_headers "${CMAKE_CURRENT_SOURCE_DIR}/shared/include" "*.h")
add_library(rd_shared STATIC ${rd_shared_sources} ${rd_shared_headers})
target_include_directories(rd_shared PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/shared/include)
target_compile_features(rd_shared PUBLIC cxx_std_23)
target_link_libraries(rd_shared PUBLIC nlohmann_json::nlohmann_json)

add_commonlibsse_plugin(${PROJECT_NAME} SOURCES ${headers} ${sources})
target_link_libraries(${PROJECT_NAME} PRIVATE rd_shared)

target_include_directories(${PROJECT_NAME}
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/extern/SKSEMenuFramework
        ${CMAKE_CURRENT_SOURCE_DIR}/extern/Detours
)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)

# Debug logging (RDME_DEBUG_LOG and the debug-only blocks) is compiled in for the Debug build only
target_compile_definitions(${PROJECT_NAME} PRIVATE "$<$<CONFIG:Debug>:RDME_DEBUG_LOGGING>")

target_precompile_headers(${PROJECT_NAME} PRIVATE include/PCH.h)

include(cmake/detours.cmake)

# RemoveDrainsLLM.exe: out-of-process llama.cpp worker for the optional AI pack.
# It lives outside src/ because src/**/*.cpp is globbed into the DLL.
# The llama/ggml imported targets declare C compile features, so the C language must be enabled.
enable_language(C)
find_package(llama CONFIG REQUIRED)
collect_project_files(rd_worker_sources "${CMAKE_CURRENT_SOURCE_DIR}/tools/llm-worker" "*.cpp")
collect_project_files(rd_worker_headers "${CMAKE_CURRENT_SOURCE_DIR}/tools/llm-worker" "*.h")
add_executable(RemoveDrainsLLM ${rd_worker_sources} ${rd_worker_headers})
target_compile_features(RemoveDrainsLLM PRIVATE cxx_std_23)
# Prompts.h holds non-ASCII examples; keep string literals UTF-8 whatever the system code page.
target_compile_options(RemoveDrainsLLM PRIVATE /utf-8)
target_link_libraries(RemoveDrainsLLM PRIVATE rd_shared llama nlohmann_json::nlohmann_json)

# Language packs (contracts/language-pack.md) sit in languages/ next to the worker; copied next to
# the built exe too, so --eval and --detect work from the build folder.
set(RD_LANGUAGES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shared/languages")
add_custom_command(
    TARGET RemoveDrainsLLM POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${RD_LANGUAGES_DIR}" "$<TARGET_FILE_DIR:RemoveDrainsLLM>/languages"
    VERBATIM
)

option(RD_BUILD_TESTS "Build unit tests" ON)
if(RD_BUILD_TESTS)
    find_package(Catch2 3 CONFIG REQUIRED)
    enable_testing()
    add_executable(rd_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/shared_tests.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/cost_model_tests.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/cache_file_tests.cpp
    )
    target_compile_features(rd_tests PRIVATE cxx_std_23)
    target_link_libraries(rd_tests PRIVATE rd_shared Catch2::Catch2WithMain)
    target_compile_definitions(rd_tests PRIVATE RD_LANGUAGES_DIR="${RD_LANGUAGES_DIR}")
    target_compile_options(rd_tests PRIVATE /utf-8)  # the tests hold Chinese and Portuguese literals
    add_test(NAME rd_tests COMMAND rd_tests)
endif()

# The worker is deployed from optimized builds only: a Debug worker (unoptimized llama.cpp) evaluates
# prompts about 6x slower and misses the plugin's start deadline in game.
if(DEFINED OUTPUT_FOLDER AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(AI_PACK_FOLDER "${OUTPUT_FOLDER}/SKSE/Plugins/RemoveDrains")
    add_custom_command(
        TARGET RemoveDrainsLLM POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${AI_PACK_FOLDER}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:RemoveDrainsLLM>"
            "${AI_PACK_FOLDER}/$<TARGET_FILE_NAME:RemoveDrainsLLM>"
        VERBATIM
    )
endif()

if(DEFINED OUTPUT_FOLDER)
    set(DLL_FOLDER "${OUTPUT_FOLDER}/SKSE/Plugins")
    message(STATUS "SKSE plugin output folder: ${DLL_FOLDER}")
    add_custom_command(
        TARGET "${PROJECT_NAME}" POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${DLL_FOLDER}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:${PROJECT_NAME}>"
            "${DLL_FOLDER}/$<TARGET_FILE_NAME:${PROJECT_NAME}>"
        # Read-only data of the main download (specs/004-prebuilt-description-cache): the language
        # packs, which the plugin and the AI pack's worker both read from this folder.
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${RD_LANGUAGES_DIR}" "${DLL_FOLDER}/RemoveDrains/languages"
        VERBATIM
    )
    # The base description cache, once the author has produced it (RemoveDrainsLLM --build-base).
    set(RD_BASE_CACHE "${CMAKE_CURRENT_SOURCE_DIR}/shared/base-cache/descriptions.base.json")
    if(EXISTS "${RD_BASE_CACHE}")
        add_custom_command(
            TARGET "${PROJECT_NAME}" POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${RD_BASE_CACHE}"
                "${DLL_FOLDER}/RemoveDrains/descriptions.base.json"
            VERBATIM
        )
    endif()
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_custom_command(
            TARGET "${PROJECT_NAME}" POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_PDB_FILE:${PROJECT_NAME}>"
                "${DLL_FOLDER}/$<TARGET_PDB_FILE_NAME:${PROJECT_NAME}>"
            VERBATIM
        )
    endif()
endif()
