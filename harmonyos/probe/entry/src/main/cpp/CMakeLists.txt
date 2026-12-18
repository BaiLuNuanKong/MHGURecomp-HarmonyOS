cmake_minimum_required(VERSION 3.16)
project(VkProbe LANGUAGES C CXX)

if(DEFINED PACKAGE_FIND_FILE)
    include(${PACKAGE_FIND_FILE})
endif()

set(SDL_SHARED ON CACHE BOOL "")
set(SDL_STATIC OFF CACHE BOOL "")
set(SDL_TEST_LIBRARY OFF CACHE BOOL "")
set(SDL_TESTS OFF CACHE BOOL "")
set(SDL_EXAMPLES OFF CACHE BOOL "")
set(SDL_VULKAN ON CACHE BOOL "")
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../../.cache/SDL" SDL)

set(SHADERC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../build/ohos/arm64-v8a/shaderc-2026.4")
if(NOT EXISTS "${SHADERC_ROOT}/lib/libshaderc_combined.a")
    message(FATAL_ERROR "Run python -I -B harmonyos/deps/build_shaderc.py from the repo root first")
endif()
add_library(shaderc_combined STATIC IMPORTED)
set_target_properties(shaderc_combined PROPERTIES
    IMPORTED_LOCATION "${SHADERC_ROOT}/lib/libshaderc_combined.a"
    INTERFACE_INCLUDE_DIRECTORIES "${SHADERC_ROOT}/include")

add_library(main SHARED probe.c addr_probe.c caps_probe.c shaderc_probe.c triangle.c)
set_target_properties(main PROPERTIES LINKER_LANGUAGE CXX)
target_compile_features(main PRIVATE c_std_11)
target_compile_options(main PRIVATE -Wall -Wextra)
target_link_options(main PRIVATE -static-libstdc++ -pthread -Wl,--no-undefined -Wl,--exclude-libs,ALL)
target_link_libraries(main PRIVATE SDL3::SDL3 vulkan hilog_ndk.z shaderc_combined)
