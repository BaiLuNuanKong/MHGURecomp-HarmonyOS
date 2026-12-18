cmake_minimum_required(VERSION 3.16)
project(MHGURecomp LANGUAGES C CXX)

if(DEFINED PACKAGE_FIND_FILE)
    include(${PACKAGE_FIND_FILE})
endif()

set(HARMONY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
set(MHGU_ROOT "${HARMONY_ROOT}/..")
set(SDL_SRC_DIR "${HARMONY_ROOT}/.cache/SDL")
set(OHOS_LIBS "${HARMONY_ROOT}/build/ohos/arm64-v8a")

set(SDL_SHARED ON CACHE BOOL "")
set(SDL_STATIC OFF CACHE BOOL "")
set(SDL_TEST_LIBRARY OFF CACHE BOOL "")
set(SDL_TESTS OFF CACHE BOOL "")
set(SDL_EXAMPLES OFF CACHE BOOL "")
set(SDL_VULKAN ON CACHE BOOL "")
add_subdirectory("${SDL_SRC_DIR}" SDL)

function(import_static_lib target_name lib_path inc_dir)
    if(NOT EXISTS "${lib_path}")
        message(FATAL_ERROR "Missing prebuilt static library: ${lib_path}")
    endif()
    add_library(${target_name} STATIC IMPORTED)
    set_target_properties(${target_name} PROPERTIES
        IMPORTED_LOCATION "${lib_path}"
        INTERFACE_INCLUDE_DIRECTORIES "${inc_dir}")
endfunction()

import_static_lib(mhgu_zstd "${OHOS_LIBS}/zstd-1.5.7/lib/libzstd.a" "${OHOS_LIBS}/zstd-1.5.7/include")
import_static_lib(mhgu_avformat "${OHOS_LIBS}/ffmpeg-9.0.2/lib/libavformat.a" "${OHOS_LIBS}/ffmpeg-9.0.2/include")
import_static_lib(mhgu_avcodec "${OHOS_LIBS}/ffmpeg-9.0.2/lib/libavcodec.a" "${OHOS_LIBS}/ffmpeg-9.0.2/include")
import_static_lib(mhgu_avutil "${OHOS_LIBS}/ffmpeg-9.0.2/lib/libavutil.a" "${OHOS_LIBS}/ffmpeg-9.0.2/include")
import_static_lib(mhgu_shaderc "${OHOS_LIBS}/shaderc-2026.4/lib/libshaderc_combined.a" "${OHOS_LIBS}/shaderc-2026.4/include")

file(GLOB_RECURSE RUNTIME_SRCS CONFIGURE_DEPENDS
    "${MHGU_ROOT}/runtime/*.c"
    "${MHGU_ROOT}/runtime/*.cpp"
)
list(FILTER RUNTIME_SRCS EXCLUDE REGEX ".*/runtime/platform/(linux_glibc|linux_sdl|windows|android)\\.c$")
list(FILTER RUNTIME_SRCS EXCLUDE REGEX ".*/runtime/nvn/vulkan/ns_dlopen\\.cpp$")

set(IMGUI_DIR "${MHGU_ROOT}/third_party/cimgui")
set(IMGUI_SRCS
    "${IMGUI_DIR}/cimgui.cpp"
    "${IMGUI_DIR}/imgui/imgui.cpp"
    "${IMGUI_DIR}/imgui/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui/imgui_widgets.cpp"
    "${IMGUI_DIR}/imgui/imgui_demo.cpp"
    "${IMGUI_DIR}/imgui/backends/imgui_impl_vulkan.cpp"
)

set(ENET_DIR "${MHGU_ROOT}/third_party/enet")
set(ENET_SRCS
    "${ENET_DIR}/callbacks.c"
    "${ENET_DIR}/compress.c"
    "${ENET_DIR}/host.c"
    "${ENET_DIR}/list.c"
    "${ENET_DIR}/packet.c"
    "${ENET_DIR}/peer.c"
    "${ENET_DIR}/protocol.c"
    "${ENET_DIR}/unix.c"
)

set(FSR_DIR "${MHGU_ROOT}/third_party/fsr-vulkan")
set(FFX_DIR "${FSR_DIR}/upstream/ffx-1.1.4/sdk")
set(FSR_C_SRCS
    "${FSR_DIR}/src/ffx_vk_portable.c"
    "${FSR_DIR}/src/ffx_fsr3_glsl.c"
)
set(FSR_CXX_SRCS
    "${FSR_DIR}/src/ffx_vk_fsr3_portable.cpp"
    "${FSR_DIR}/src/ffx_fsr3_shaderblobs.cpp"
    "${FFX_DIR}/src/shared/ffx_assert.cpp"
    "${FFX_DIR}/src/shared/ffx_message.cpp"
    "${FFX_DIR}/src/shared/ffx_object_management.cpp"
    "${FFX_DIR}/src/shared/ffx_breadcrumbs_list.cpp"
    "${FFX_DIR}/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp"
    "${FFX_DIR}/src/backends/vk/ffx_vk.cpp"
    "${FFX_DIR}/src/backends/shared/ffx_shader_blobs.cpp"
)

set(SGSR2_DIR "${MHGU_ROOT}/third_party/sgsr2")
set(SGSR2_SRCS "${SGSR2_DIR}/src/sgsr2_glsl.c")
set(UPDATER_SRCS "${MHGU_ROOT}/updater/sha256.c")

add_library(main SHARED
    ${RUNTIME_SRCS}
    ${IMGUI_SRCS}
    ${ENET_SRCS}
    ${FSR_C_SRCS}
    ${FSR_CXX_SRCS}
    ${SGSR2_SRCS}
    ${UPDATER_SRCS}
    "${CMAKE_CURRENT_SOURCE_DIR}/ohos_exit_bridge.c"
)
set_target_properties(main PROPERTIES LINKER_LANGUAGE CXX)

target_include_directories(main PRIVATE
    "${MHGU_ROOT}/runtime"
    "${MHGU_ROOT}/third_party/vk_mem_alloc"
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/imgui"
    "${ENET_DIR}/include"
    "${SGSR2_DIR}/src"
    "${FSR_DIR}/include"
    "${FFX_DIR}/include"
    "${FFX_DIR}/src/shared"
    "${FFX_DIR}/src/components"
    "${FFX_DIR}/src/backends/shared"
    "${FFX_DIR}/src/backends/shared/blob_accessors"
    "${SDL_SRC_DIR}/include"
)

set(RT_COMMON_FLAGS -O2 -fPIC -Wall)
foreach(src IN LISTS RUNTIME_SRCS)
    if(src MATCHES "/runtime/net/ryusrv/.*\\.cpp$")
        set_source_files_properties("${src}" PROPERTIES COMPILE_OPTIONS "-std=c++20;-O2;-fPIC;-Wall;-I${MHGU_ROOT}/runtime/net/ryusrv/shim;-I${MHGU_ROOT}/runtime/net/ryusrv")
    elseif(src MATCHES "/runtime/nvn/vulkan/vma\\.cpp$")
        set_source_files_properties("${src}" PROPERTIES COMPILE_OPTIONS "-O2;-fPIC;-Wall")
    elseif(src MATCHES "\\.cpp$")
        set_source_files_properties("${src}" PROPERTIES COMPILE_OPTIONS "-std=c++17;-O2;-fPIC;-Wall;-fvisibility=hidden;-DCIMGUI_NO_EXPORT")
    else()
        set_source_files_properties("${src}" PROPERTIES COMPILE_OPTIONS "-std=gnu11;-O2;-fPIC;-Wall;-fno-strict-aliasing;-Wno-unused-function")
    endif()
endforeach()

set_source_files_properties("${MHGU_ROOT}/runtime/forge_imgui.c" PROPERTIES
    COMPILE_OPTIONS "-std=gnu11;-O2;-fPIC;-Wall;-fno-strict-aliasing;-Wno-unused-function;-DCIMGUI_NO_EXPORT;-Wno-unused-variable")
set_source_files_properties(
    "${MHGU_ROOT}/runtime/main.c"
    "${MHGU_ROOT}/runtime/settings_panel.cpp"
    PROPERTIES COMPILE_DEFINITIONS "MHGU_VERSION=\"ohos-dev\"")
set_source_files_properties("${MHGU_ROOT}/runtime/gamelib.c" PROPERTIES
    COMPILE_DEFINITIONS "GAMELIB_ID=\"ohos-dev\"")
set_source_files_properties("${MHGU_ROOT}/runtime/nvn/vulkan/exec.c" PROPERTIES
    COMPILE_DEFINITIONS "SHADER_ID=\"ohos-dev\"")

set_source_files_properties(${IMGUI_SRCS} PROPERTIES
    COMPILE_OPTIONS "-std=c++17;-O2;-fPIC;-w;-fvisibility=hidden;-DCIMGUI_NO_EXPORT")
set_source_files_properties(${ENET_SRCS} PROPERTIES
    COMPILE_OPTIONS "-O2;-fPIC;-w;-DHAS_FCNTL;-DHAS_POLL;-DHAS_GETADDRINFO;-DHAS_GETNAMEINFO;-DHAS_INET_PTON;-DHAS_INET_NTOP;-DHAS_MSGHDR_FLAGS;-DHAS_SOCKLEN_T")

set(FSR_DEFS
    "-DFFX_VK_PORTABLE_HAS_FSR3_UPSCALER=1"
    "-DFFX_FSR3UPSCALER=1"
    "-DDISABLE_FFX_DEBUG_BREAK=1"
)
set_source_files_properties(${FSR_C_SRCS} PROPERTIES
    COMPILE_OPTIONS "-std=c11;-O2;-fPIC;-w"
    COMPILE_DEFINITIONS "${FSR_DEFS}")
set_source_files_properties("${FSR_DIR}/src/ffx_fsr3_glsl.c" PROPERTIES
    COMPILE_DEFINITIONS "${FSR_DEFS};FFX_GPU_DIR=\"${FFX_DIR}/include/FidelityFX/gpu\";FFX_PASS_DIR=\"${FFX_DIR}/src/backends/vk/shaders/fsr3upscaler\"")
set_source_files_properties(${FSR_CXX_SRCS} PROPERTIES
    COMPILE_OPTIONS "-std=c++17;-O2;-fPIC;-w;-include;${FSR_DIR}/src/ffx_1_1_4_portability.hpp"
    COMPILE_DEFINITIONS "${FSR_DEFS}")

set_source_files_properties(${SGSR2_SRCS} PROPERTIES
    COMPILE_OPTIONS "-std=c11;-O2;-fPIC"
    COMPILE_DEFINITIONS "SGSR2_GLSL_DIR=\"${SGSR2_DIR}/glsl\"")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/ohos_exit_bridge.c" PROPERTIES
    COMPILE_OPTIONS "-std=gnu11;-O2;-fPIC;-Wall")
set_source_files_properties(${UPDATER_SRCS} PROPERTIES
    COMPILE_OPTIONS "-O2;-fPIC;-Wall"
    COMPILE_DEFINITIONS "MHGU_VERSION=\"ohos-dev\"")

target_link_options(main PRIVATE
    -static-libstdc++
    -pthread
    -Wl,--no-undefined
    -Wl,-z,max-page-size=16384
    -Wl,--exclude-libs,ALL
)

target_link_libraries(main PRIVATE
    SDL3::SDL3
    mhgu_zstd
    mhgu_avformat
    mhgu_avcodec
    mhgu_avutil
    mhgu_shaderc
    vulkan
    z
    hilog_ndk.z
    ohgame_controller.z
    ace_napi.z
)
