# Toolchain: build for Linux ARM64 (aarch64) on a Linux x86-64 PC, with
# clang and lld against an Ubuntu 24.04 arm64 sysroot.
#
# tools/setup_linux_arm64_cross.sh downloads the sysroot to
# out/toolchain/linux-arm64-sysroot. Use the preset:
# cmake --preset linux-arm64-release-cross (or ./build.sh --arm64).
#
#   ARM64_SYSROOT  the sysroot (default <repo>/out/toolchain/linux-arm64-sysroot)
#   LLVM_SUFFIX    clang/lld name suffix (default -20)
#   REXGLUE_HOST_TOOL  the x86-64 rexglue codegen tool (CMakeLists.txt)
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

get_filename_component(_repo "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT ARM64_SYSROOT)
  set(ARM64_SYSROOT "${_repo}/out/toolchain/linux-arm64-sysroot")
endif()
if(NOT DEFINED LLVM_SUFFIX)
  set(LLVM_SUFFIX "-20")
endif()
if(NOT EXISTS "${ARM64_SYSROOT}/usr/lib/aarch64-linux-gnu/crt1.o")
  message(FATAL_ERROR "No ARM64 sysroot in ${ARM64_SYSROOT}: run tools/setup_linux_arm64_cross.sh")
endif()
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ARM64_SYSROOT LLVM_SUFFIX)

find_program(_clang NAMES clang${LLVM_SUFFIX} clang REQUIRED)
find_program(_clangxx NAMES clang++${LLVM_SUFFIX} clang++ REQUIRED)
find_program(_ar NAMES llvm-ar${LLVM_SUFFIX} llvm-ar)
find_program(_ranlib NAMES llvm-ranlib${LLVM_SUFFIX} llvm-ranlib)
find_program(_strip NAMES llvm-strip${LLVM_SUFFIX} llvm-strip)
set(CMAKE_C_COMPILER "${_clang}")
set(CMAKE_CXX_COMPILER "${_clangxx}")
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-gnu)
if(_ar)
  set(CMAKE_AR "${_ar}")
endif()
if(_ranlib)
  set(CMAKE_RANLIB "${_ranlib}")
endif()
if(_strip)
  set(CMAKE_STRIP "${_strip}")
endif()
set(CMAKE_SYSROOT "${ARM64_SYSROOT}")
set(CMAKE_LINKER_TYPE LLD)
foreach(_kind EXE SHARED MODULE)
  set(CMAKE_${_kind}_LINKER_FLAGS_INIT "-fuse-ld=lld")
endforeach()

# Libraries, headers and pkg-config files from the sysroot; programs (glslc,
# wayland-scanner, pkg-config itself) from the host.
set(CMAKE_FIND_ROOT_PATH "${ARM64_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${ARM64_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR}
    "${ARM64_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${ARM64_SYSROOT}/usr/lib/pkgconfig:${ARM64_SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
