cmake_minimum_required(VERSION 3.27)
project(alpha_ring)

set(CMAKE_CXX_STANDARD 17)

find_package(SDL2 CONFIG REQUIRED)
find_package(SDL2_mixer CONFIG REQUIRED)

set(VERSION "1.3528.0.0")

file(READ "${CMAKE_SOURCE_DIR}/VERSION" DELTARING_VERSION)
string(STRIP "${DELTARING_VERSION}" DELTARING_VERSION)
if (NOT DELTARING_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
    message(FATAL_ERROR "Invalid VERSION file content: '${DELTARING_VERSION}'")
endif()
set(DELTARING_VERSION_MAJOR "${CMAKE_MATCH_1}")
set(DELTARING_VERSION_MINOR "${CMAKE_MATCH_2}")
set(DELTARING_VERSION_PATCH "${CMAKE_MATCH_3}")

set(WRAPPER_NAME "WTSAPI32")
set(WRAPPER_DLL_NAME "${WRAPPER_NAME}.dll")

set(LIBRARY_LIST
        minhook imgui lua spdlog tinyxml2
        utils game
        Version
)

include_directories(${CMAKE_SOURCE_DIR}/src)

# json
include_directories(${CMAKE_SOURCE_DIR}/lib/json/include)

# imgui
add_library(imgui SHARED IMPORTED)
include_directories(${CMAKE_SOURCE_DIR}/lib/imgui/inc)
set_target_properties(imgui PROPERTIES IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/lib/imgui/lib/release/imgui.lib")

# lua
add_library(lua SHARED IMPORTED)
include_directories(${CMAKE_SOURCE_DIR}/lib/lua/inc)
set_target_properties(lua PROPERTIES IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/lib/lua/lib/release/lua.lib")

# spdlog
add_library(spdlog SHARED IMPORTED)
include_directories(${CMAKE_SOURCE_DIR}/lib/spdlog/inc)
set_target_properties(spdlog PROPERTIES IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/lib/spdlog/lib/release/spdlog.lib")

# tinyxml2
add_library(tinyxml2 SHARED IMPORTED)
include_directories(${CMAKE_SOURCE_DIR}/lib/tinyxml2/inc)
set_target_properties(tinyxml2 PROPERTIES IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/lib/tinyxml2/lib/release/tinyxml2.lib")

# minhook
add_library(minhook SHARED IMPORTED)
include_directories(${CMAKE_SOURCE_DIR}/lib/minhook/inc)
# set_target_properties(minhook PROPERTIES IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/lib/minhook/lib/${CMAKE_BUILD_TYPE}/libMinHook.x64.lib")
set_target_properties(minhook PROPERTIES IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/lib/minhook/lib/release/libMinHook.x64.lib")

# utils
file(GLOB_RECURSE UTILS_SRC CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/lib/utils/src/*.cpp)
include_directories(${CMAKE_SOURCE_DIR}/lib/utils/inc)
add_library(utils ${UTILS_SRC} "lib/game/inc/${VERSION}/offset_groundhog.h" "lib/game/inc/${VERSION}/offset_halo1.h" "lib/game/inc/${VERSION}/offset_halo2.h" "lib/game/inc/${VERSION}/offset_halo3.h" "lib/game/inc/${VERSION}/offset_halo3odst.h" "lib/game/inc/${VERSION}/offset_halo4.h" "lib/game/inc/${VERSION}/offset_haloreach.h" "lib/game/inc/${VERSION}/offset_mcc.h")

# game
file(GLOB_RECURSE GAME_SRC CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/lib/game/src/*.cpp)
include_directories(${CMAKE_SOURCE_DIR}/lib/game/inc)
include_directories(${CMAKE_SOURCE_DIR}/lib/game/inc/${VERSION})
add_library(game ${GAME_SRC} "lib/game/inc/${VERSION}/offset_groundhog.h" "lib/game/inc/${VERSION}/offset_halo1.h" "lib/game/inc/${VERSION}/offset_halo2.h" "lib/game/inc/${VERSION}/offset_halo3.h" "lib/game/inc/${VERSION}/offset_halo3odst.h" "lib/game/inc/${VERSION}/offset_halo4.h" "lib/game/inc/${VERSION}/offset_haloreach.h" "lib/game/inc/${VERSION}/offset_mcc.h")

# disable warning c4996
add_definitions(-D_SILENCE_ALL_MS_EXT_DEPRECATION_WARNINGS)
add_definitions(-DIMGUI_DEFINE_MATH_OPERATORS)
# MSVC 17.10+ constexpr-constructs std::mutex, which crashes on older msvcp140 runtimes that some
# Proton prefixes still ship (MCC "Fatal error" at launch).
add_compile_definitions(_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)

add_compile_definitions(WRAPPER_DLL_NAME="${WRAPPER_DLL_NAME}")
add_compile_definitions(GAME_VERSION="${VERSION}")

file(GLOB_RECURSE CORE_SRC CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/src/*.cpp
    ${CMAKE_SOURCE_DIR}/src/*.c
)

add_library(${WRAPPER_NAME} SHARED ${CORE_SRC} "lib/game/inc/${VERSION}/offset_groundhog.h" "lib/game/inc/${VERSION}/offset_halo1.h" "lib/game/inc/${VERSION}/offset_halo2.h" "lib/game/inc/${VERSION}/offset_halo3.h" "lib/game/inc/${VERSION}/offset_halo3odst.h" "lib/game/inc/${VERSION}/offset_halo4.h" "lib/game/inc/${VERSION}/offset_haloreach.h" "lib/game/inc/${VERSION}/offset_mcc.h")

target_link_libraries(${WRAPPER_NAME} PUBLIC ${LIBRARY_LIST}
    SDL2::SDL2-static
    SDL2_mixer::SDL2_mixer-static
)

if (MSVC)
    target_link_options(${WRAPPER_NAME} PUBLIC /DEBUG)
else ()
    target_link_options(${WRAPPER_NAME} PUBLIC -g)
endif()

if (WIN32)
    set(DELTARING_FILE_TYPE "VFT_DLL")
    set(DELTARING_FILE_DESCRIPTION "DeltaRing")
    set(DELTARING_ORIGINAL_FILENAME "DeltaRing.dll")
    configure_file("${CMAKE_SOURCE_DIR}/release/version.rc.in" "${CMAKE_BINARY_DIR}/deltaring_mod_version.rc" @ONLY)
    target_sources(${WRAPPER_NAME} PRIVATE "${CMAKE_BINARY_DIR}/deltaring_mod_version.rc")
endif()

add_subdirectory(release)

# The offset lookup an MCC update gets (src/offsets), run over the installed game's files (tools/offsets).
add_executable(offset_test tools/offsets/offset_test.cpp src/offsets/Pattern.cpp src/offsets/Tables.cpp)

# Tests that need no game (tests/): one program per file, built on request, with assert() on in Release too.
file(GLOB TEST_SRC CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/*_test.cpp)
add_custom_target(tests)
foreach (test_file ${TEST_SRC})
    get_filename_component(test_name ${test_file} NAME_WE)
    add_executable(${test_name} EXCLUDE_FROM_ALL ${test_file})
    if (MSVC)
        target_compile_options(${test_name} PRIVATE /UNDEBUG /W4)
    endif()
    if (test_name MATCHES "^release_")
        target_link_libraries(${test_name} PRIVATE deltaring_setup_test deltaring_common_test ws2_32)
        target_compile_definitions(${test_name} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        set_target_properties(${test_name} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
    endif()
    add_dependencies(tests ${test_name})
endforeach()

install(TARGETS ${WRAPPER_NAME} DESTINATION "${MCC_DIR}/mcc/binaries/win64")
install(DIRECTORY "${CMAKE_SOURCE_DIR}/res/" DESTINATION "${MCC_DIR}/alpha_ring")