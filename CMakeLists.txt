# asura_wrath - ReXGlue Recompiled Project
#
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
project(asura_wrath LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# CPU flags (-march=native or -msse4.1) are chosen by build.sh.

# Build the SDK from the pinned submodule. Project-side changes only; the
# SDK tree under thirdparty/ is kept unmodified.
set(REXSDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexglue" CACHE PATH "Path to rexglue-sdk source tree")

# mantra (the default renderer) is Vulkan; the SDK leaves Vulkan off on
# Windows unless asked (it defaults to D3D12 there).
if(WIN32)
  set(REXGLUE_USE_VULKAN ON CACHE BOOL "Enable Vulkan graphics backend (mantra needs it)" FORCE)
endif()

# Building for Windows on Linux (cmake/windows-cross.cmake): the codegen step
# (generated/rexglue.cmake) runs $<TARGET_FILE:rex::rexglue>, a Windows .exe
# here. Run the Linux build's rexglue instead (./build.sh builds it). Only the
# codegen command is changed; every other add_custom_command passes through.
if(CMAKE_CROSSCOMPILING AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
  set(REXGLUE_HOST_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexglue/out/linux-amd64/rexglue"
      CACHE FILEPATH "Linux rexglue tool for codegen in Windows cross builds")
  if(NOT EXISTS "${REXGLUE_HOST_TOOL}")
    message(FATAL_ERROR "Windows cross build: no Linux rexglue at ${REXGLUE_HOST_TOOL}. "
                        "Build for Linux first (./build.sh), or set REXGLUE_HOST_TOOL.")
  endif()
  # Forwards each argument as a bracket argument: re-expanding ${ARGV} would
  # split arguments that hold semicolons, such as $<...:a;b> expressions.
  function(add_custom_command)
    set(_call "_add_custom_command(")
    math(EXPR _last "${ARGC} - 1")
    foreach(_i RANGE ${_last})
      string(REPLACE "$<TARGET_FILE:rex::rexglue>" "${REXGLUE_HOST_TOOL}" _arg "${ARGV${_i}}")
      string(APPEND _call " [==[${_arg}]==]")
    endforeach()
    cmake_language(EVAL CODE "${_call})")
  endfunction()
endif()

include(generated/rexglue.cmake)

# The OS layer (src/platform/platform.h): one set of files per OS, shared by
# the executable, the mantra plugin and mantra_shadergen.
if(WIN32)
    set(ASURA_PLATFORM_SOURCES ${CMAKE_SOURCE_DIR}/src/platform/platform_win.cpp)
elseif(ANDROID)
    set(ASURA_PLATFORM_SOURCES ${CMAKE_SOURCE_DIR}/src/platform/platform_posix.cpp
                               ${CMAKE_SOURCE_DIR}/src/platform/platform_android.cpp)
else()
    set(ASURA_PLATFORM_SOURCES ${CMAKE_SOURCE_DIR}/src/platform/platform_posix.cpp
                               ${CMAKE_SOURCE_DIR}/src/platform/platform_linux.cpp)
endif()

# What the desktop and Android apps do differently (src/app/platform_app.h).
if(ANDROID)
    set(ASURA_APP_VARIANT_SOURCE src/app/platform_app_android.cpp)
else()
    set(ASURA_APP_VARIANT_SOURCE src/app/platform_app_desktop.cpp)
endif()

# Sources
set(ASURAWRATH_SOURCES
    src/main.cpp
    ${ASURA_APP_VARIANT_SOURCE}
    src/debug/fault_report.cpp
    src/debug/compact_log_sink.cpp
    src/game/frame_rate.cpp
    src/game/script_frame_scale.cpp
    src/game/skip_intro.cpp
    src/game/game_files.cpp
    src/game/game_check.cpp
    src/game/graphics_effects.cpp
    src/game/button_prompts.cpp
    src/game/package_unpack.cpp
    src/game/bink_native.cpp
    src/game/spin_wait.cpp
    src/game/lzx_guard.cpp
    src/game/cutscene_bars.cpp
    src/game/scaleform_layout.cpp
    src/game/gfx_script.cpp
    # The keyboard and mouse PC controls' fight extras: desktop only (their
    # headers stub them on Android).
    $<$<NOT:$<PLATFORM_ID:Android>>:src/game/qte_prompt_style.cpp>
    $<$<NOT:$<PLATFORM_ID:Android>>:src/game/aim_shot.cpp>
    src/game/scaleform_pointer.cpp
    src/game/camera.cpp
    src/game/matinee_curves.cpp
    src/game/translation.cpp
    src/game/game_state.cpp
    src/platform/gpu_driver.cpp
    src/input/controller_mappings.cpp
    src/input/pad_remap.cpp
    src/input/key_event_pad.cpp
    src/input/menu_gestures.cpp
    src/input/active_device.cpp
    src/input/control_scheme.cpp
    src/input/keyboard_mouse.cpp
    ${ASURA_PLATFORM_SOURCES}
    src/ui/about_info.cpp
    src/ui/game_assets.cpp
    src/ui/game_font.cpp
    src/ui/fps_counter.cpp
    src/ui/game_toast.cpp
    src/ui/controller_setup.cpp
    src/ui/dlc.cpp
    src/ui/backup.cpp
    src/ui/beside_launcher.cpp
    src/ui/zip_reader.cpp
    src/ui/launcher.cpp
    src/ui/launcher_theme.cpp
    src/ui/launcher_nav.cpp
    src/ui/pad_style.cpp
    src/ui/launcher_text.cpp
    src/ui/notice_toast.cpp
    src/ui/recomp_launcher.cpp
    src/ui/discord_presence.cpp
    src/ui/report_bundle.cpp
    src/ui/save_data.cpp
    src/ui/save_slots.cpp
    src/ui/translation.cpp
    src/ui/window_icon.cpp
    src/ui/window_fit.cpp
    $<$<PLATFORM_ID:Windows>:src/res/asura_wrath.rc>
    $<$<PLATFORM_ID:Windows>:src/res/utf8.manifest>
)

if(WIN32)
    add_executable(asura_wrath WIN32 ${ASURAWRATH_SOURCES})
elseif(ANDROID)
    # Android: libasura_wrath.so, loaded by the app's activity (android/),
    # which calls its SDL_main.
    add_library(asura_wrath SHARED ${ASURAWRATH_SOURCES})
    # The NDK's libc++ keeps std::jthread behind its experimental flag.
    target_compile_options(asura_wrath PRIVATE -fexperimental-library)
    # Custom Vulkan drivers (Turnip, newer Qualcomm ones) for Snapdragon
    # phones: libadrenotools (BSD-2-Clause), arm64 only. Its hook libraries
    # (libhook_impl.so, libmain_hook.so, ...) go in the APK next to ours; on
    # other ABIs empty stand-ins of the same names keep gradle's target list
    # the same (android/app/build.gradle.kts).
    if(CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
        include(FetchContent)
        FetchContent_Declare(adrenotools
            GIT_REPOSITORY https://github.com/bylaws/libadrenotools.git
            GIT_TAG 8fae8ce254dfc1344527e05301e43f37dea2df80
            GIT_SUBMODULES_RECURSE TRUE)
        FetchContent_MakeAvailable(adrenotools)
        target_link_libraries(asura_wrath PRIVATE adrenotools)
        target_compile_definitions(asura_wrath PRIVATE ASURA_ADRENOTOOLS)
    else()
        foreach(_hook hook_impl main_hook file_redirect_hook gsl_alloc_hook)
            add_library(${_hook} SHARED "${CMAKE_SOURCE_DIR}/src/platform/empty.cpp")
        endforeach()
    endif()
else()
    add_executable(asura_wrath ${ASURAWRATH_SOURCES})
endif()

# Discord status (src/ui/discord_presence.h): the Discord application's id
# (discord.com/developers). Taken from, first found: -DASURA_DISCORD_CLIENT_ID=,
# the ASURA_DISCORD_CLIENT_ID environment variable when configuring, or a line
# ASURA_DISCORD_CLIENT_ID=<id> in .env next to this file (not in git). Empty:
# off, unless ASURA_DISCORD_CLIENT_ID is set in the environment when the game runs.
set(ASURA_DISCORD_CLIENT_ID "" CACHE STRING "Discord application id for the Discord status")
set(_asura_discord_id "${ASURA_DISCORD_CLIENT_ID}")
if(NOT _asura_discord_id AND DEFINED ENV{ASURA_DISCORD_CLIENT_ID})
  set(_asura_discord_id "$ENV{ASURA_DISCORD_CLIENT_ID}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/.env")
if(NOT _asura_discord_id AND EXISTS "${CMAKE_SOURCE_DIR}/.env")
  file(STRINGS "${CMAKE_SOURCE_DIR}/.env" _asura_env_lines REGEX "^[ \t]*ASURA_DISCORD_CLIENT_ID[ \t]*=")
  foreach(_line IN LISTS _asura_env_lines)
    string(REGEX REPLACE "^[^=]*=[ \t]*[\"']?([0-9]*)[\"']?[ \t\r]*$" "\\1" _asura_discord_id "${_line}")
  endforeach()
endif()
if(NOT _asura_discord_id MATCHES "^[0-9]*$")
  message(FATAL_ERROR "ASURA_DISCORD_CLIENT_ID must be digits only: ${_asura_discord_id}")
endif()
if(_asura_discord_id)
  message(STATUS "Discord status: application id set")
else()
  message(STATUS "Discord status: no application id (set ASURA_DISCORD_CLIENT_ID in .env)")
endif()
set_property(SOURCE src/ui/discord_presence.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             "ASURA_DISCORD_CLIENT_ID=\"${_asura_discord_id}\"")

# Settings > About shows the git commit it was built from: build_info.h is
# regenerated on every build (rewritten only when the commit or the
# modified state changes, which recompiles about_info.cpp alone).
set(ASURA_BUILD_INFO_DIR "${CMAKE_BINARY_DIR}/generated_build_info")
add_custom_target(asura_build_info
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
          "-DOUT=${ASURA_BUILD_INFO_DIR}/build_info.h"
          -P "${CMAKE_SOURCE_DIR}/tools/build_info.cmake"
  BYPRODUCTS "${ASURA_BUILD_INFO_DIR}/build_info.h"
  VERBATIM)
add_dependencies(asura_wrath asura_build_info)
set_source_files_properties(src/ui/about_info.cpp PROPERTIES
  INCLUDE_DIRECTORIES "${ASURA_BUILD_INFO_DIR}")

# The launcher lists GPUs through the SDK's VulkanInstance, whose header
# includes renderdoc_app.h.
target_include_directories(asura_wrath PRIVATE ${REXSDK_DIR}/thirdparty/renderdoc)
# The launcher extracts the game's UI fonts from its .xxx packages with
# mantra_shadergen's package reader (LZX through libmspack).
target_sources(asura_wrath PRIVATE "${CMAKE_SOURCE_DIR}/tools/mantra_shadergen/xxx_package.cpp")
target_include_directories(asura_wrath PRIVATE "${CMAKE_SOURCE_DIR}/tools/mantra_shadergen")
target_link_libraries(asura_wrath PRIVATE mspack)

# Native Bink video decoding (src/game/bink_native.cpp): FFmpeg's Bink
# decoder, built from the SDK's FFmpeg sources (read only) over the SDK's
# own libavcodec / libavutil builds, which leave it out. FFmpeg's symbols
# stay hidden inside librexruntime, so this copy doesn't clash with it.
enable_language(C)
set(ASURA_FFMPEG_DIR "${REXSDK_DIR}/thirdparty/FFmpeg")
add_library(asura_bink STATIC
    "${ASURA_FFMPEG_DIR}/libavcodec/bink.c"
    "${ASURA_FFMPEG_DIR}/libavcodec/binkdsp.c"
    "${ASURA_FFMPEG_DIR}/libavcodec/blockdsp.c"
    "${ASURA_FFMPEG_DIR}/libavcodec/hpeldsp.c"
    src/game/bink_ffmpeg_stubs.c)
target_include_directories(asura_bink PRIVATE "${ASURA_FFMPEG_DIR}")
if(WIN32)
    target_include_directories(asura_bink PRIVATE "${ASURA_FFMPEG_DIR}/compat/atomics/win32")
else()
    target_include_directories(asura_bink PRIVATE "${ASURA_FFMPEG_DIR}/compat/atomics/gcc")
endif()
target_compile_definitions(asura_bink PRIVATE HAVE_AV_CONFIG_H _USE_MATH_DEFINES)
target_compile_options(asura_bink PRIVATE -w)
set_target_properties(asura_bink PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
target_link_libraries(asura_bink PUBLIC libavcodec libavutil)
target_link_libraries(asura_wrath PRIVATE asura_bink)
set_source_files_properties(src/game/bink_native.cpp PROPERTIES
  INCLUDE_DIRECTORIES "${ASURA_FFMPEG_DIR}")

# mantra: native-renderer GPU plugin, built from this repo (src/mantra_renderer).
add_subdirectory(src/mantra_renderer)

# mantra_shadergen: offline shader translation (the launcher's shader step).
option(ASURA_BUILD_SHADERGEN "Build the mantra_shadergen tool" ON)
if(ASURA_BUILD_SHADERGEN AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32))
  add_subdirectory(tools/mantra_shadergen)
  add_subdirectory(tools/xxx_unpack)  # .xxx -> UE3 package bodies (asset extraction)
elseif(ASURA_BUILD_SHADERGEN AND ANDROID)
  add_subdirectory(tools/mantra_shadergen)  # the launcher's on-phone build
endif()

# Only the in-repo mantra renderer is built and shipped. The SDK's xenos
# renderer (rexgpu-xenos) stays defined by the SDK but out of the build.
if(TARGET rexgpu-xenos)
  set_target_properties(rexgpu-xenos PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()
rexglue_setup_target(asura_wrath GPU_PLUGINS mantra)

# The SDK writes librexruntime.so (rexruntime.dll) into its own out/ dir;
# stage it next to the executable so the $ORIGIN RUNPATH, the Windows DLL
# search and the GPU plugins find it.
if(WIN32 OR (UNIX AND NOT APPLE))
  add_custom_command(TARGET asura_wrath POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
          $<TARGET_FILE:rexruntime> $<TARGET_FILE_DIR:asura_wrath>
      VERBATIM)
endif()
if(WIN32)
  # SHGetKnownFolderPath, ShellExecuteW, CommandLineToArgvW (platform_win.cpp).
  target_link_libraries(asura_wrath PRIVATE shell32 ole32)
endif()

# The single-file build's starter (tools/winpack): tools/package.sh --windows
# appends the game's files to it.
if(WIN32)
  add_executable(asura_wrath_sfx WIN32 tools/winpack/sfx_stub.cpp src/res/asura_wrath.rc)
  target_include_directories(asura_wrath_sfx PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexglue/thirdparty/stb)
  target_link_libraries(asura_wrath_sfx PRIVATE shell32 ole32 user32)
  set_target_properties(asura_wrath_sfx PROPERTIES CXX_STANDARD 20)
  add_dependencies(asura_wrath asura_wrath_sfx)
endif()

# The project's own UI art (assets/), staged next to the executable.
add_custom_command(TARGET asura_wrath POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_CURRENT_SOURCE_DIR}/assets $<TARGET_FILE_DIR:asura_wrath>/assets
    VERBATIM)
