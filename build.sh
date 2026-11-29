#!/usr/bin/env bash
# Build Asura's Wrath Recompiled on Linux.
#
#   ./build.sh                  release build for your CPU (-march=native)
#   ./build.sh --debug          debug build
#   ./build.sh --portable       -msse4.1 baseline, runs on any SSE4.1 CPU (for sharing)
#   ./build.sh --codegen        force a full rexglue codegen re-run
#   ./build.sh --clean          wipe the build directory first
#   ./build.sh --skip-cpu-check skip the check of your CPU (building for another PC)
#   ./build.sh --windows        build for Windows x64 from Linux (clang + lld-link with
#                               Microsoft's SDK from tools/setup_windows_cross.sh;
#                               needs the Linux build first, for its codegen tool)
#   ./build.sh --windows-arm64  the same for Windows on ARM (ARM64)
#   ./build.sh --arm64          build for Linux ARM64 from Linux x86-64 (clang + lld
#                               against tools/setup_linux_arm64_cross.sh's sysroot;
#                               needs the x86-64 build first, for its codegen tool;
#                               the first one also cross-builds DXC, ~10 min)
#                               On an ARM64 Linux machine (Raspberry Pi 5, Asahi, ...)
#                               plain ./build.sh builds natively for it instead (the
#                               first one also builds DXC there, ~30+ min on a Pi).
#   ./build.sh --all            every build in turn, for packaging (tools/package.sh
#                               --all): Linux x86-64 (portable), Linux ARM64, Windows
#                               (x64 and ARM64) and Android; one that fails is reported and the
#                               others still run
#   ./build.sh --package        package what was built afterwards (tools/package.sh with
#                               the matching option; with --all: tools/package.sh --all,
#                               once every build has succeeded)
#   ./build.sh --android        the Android APKs (one per ABI plus a universal one;
#                               tools/package.sh --android; ASURA_ABIS=arm64-v8a for one;
#                               needs the Android SDK in $ANDROID_HOME or ~/Android/Sdk;
#                               the first one also cross-builds DXC, ~8 min per ABI:
#                               tools/build_dxc_android.sh)
#
# Environment:
#   CMAKE_BUILD_PARALLEL_LEVEL  compile jobs (default: every core); fewer keeps the
#                               PC usable and lowers memory use
#   ASURA_NICE                  CPU priority of the build (default 10: the desktop stays
#                               responsive; 0 = normal)
#   ASURA_CCACHE=0              don't use ccache (it's used when installed: rebuilds
#                               after --clean, a branch switch or an NDK change are then
#                               mostly cache hits)
#
# CPU flags: the SDK core uses SSSE3/SSE4.1 intrinsics but only adds -msse4.1
# to app targets, so the flags are passed here for everything, SDK included.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$REPO_ROOT"

CONFIG=release
PORTABLE=false
CODEGEN=false
CLEAN=false
CPU_CHECK=true
WINDOWS=false
WINDOWS_ARM64=false
ANDROID=false
ARM64=false
ALL=false
PACKAGE=false
PASS=()
for arg in "$@"; do
  case "$arg" in
    --debug) CONFIG=debug ;;
    --relwithdebinfo) CONFIG=relwithdebinfo ;;
    --release) CONFIG=release ;;
    --portable) PORTABLE=true ;;
    --codegen) CODEGEN=true ;;
    --clean) CLEAN=true ;;
    --skip-cpu-check) CPU_CHECK=false ;;
    --windows) WINDOWS=true ;;
    --windows-arm64) WINDOWS=true; WINDOWS_ARM64=true ;;
    --android) ANDROID=true ;;
    --arm64) ARM64=true ;;
    --all) ALL=true ;;
    --package) PACKAGE=true ;;
    -h|--help) sed -n '2,41p' "$0"; exit 0 ;;
    *) echo "[!] Unknown argument: $arg" >&2; exit 1 ;;
  esac
  case "$arg" in --debug|--relwithdebinfo|--release|--codegen|--clean) PASS+=("$arg") ;; esac
done

# A lower priority for the whole build (compilers, Gradle and ninja inherit it).
renice -n "${ASURA_NICE:-10}" $$ >/dev/null 2>&1 || true

# ccache: the cache is shared by every build directory (and kept across --clean).
CCACHE=""
if [ "${ASURA_CCACHE:-1}" != 0 ] && command -v ccache >/dev/null; then
  CCACHE="$(command -v ccache)"
  # Precompiled headers: ccache needs these to cache what uses them.
  export CCACHE_SLOPPINESS="${CCACHE_SLOPPINESS:-pch_defines,time_macros,include_file_mtime,include_file_ctime}"
  # Every target together is a few GB of objects (ccache's default is 5 GB).
  export CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-15G}"
fi
export ASURA_CCACHE_PATH="$CCACHE"  # for Gradle's CMake (android/app/build.gradle.kts)

# package_args <kind>: tools/package.sh's options for a build.
package_args() {
  case "$1" in
    linux|native) echo --appimage ;;
    arm64) echo --arm64 --appimage ;;
    *) echo "--$1" ;;
  esac
}

# --all: one run of this script per build. x86-64 first: the ARM64 and
# Windows builds run its codegen tool.
if $ALL; then
  if $WINDOWS || $ANDROID || $ARM64; then
    echo "[!] --all builds everything: drop --windows, --android and --arm64" >&2
    exit 1
  fi
  failed=()
  case "$(uname -m)" in
    aarch64|arm64) kinds=(native) ;;  # the cross builds need an x86-64 machine
    *) kinds=(linux arm64 windows windows-arm64 android) ;;
  esac
  for kind in "${kinds[@]}"; do
    echo "[+] === $kind ==="
    case "$kind" in
      linux) args=(--portable) ;;
      native) args=() ;;
      *) args=(--$kind) ;;
    esac
    "$0" "${PASS[@]}" "${args[@]}" || failed+=("$kind")
  done
  if [ ${#failed[@]} -gt 0 ]; then
    echo "[!] Failed: ${failed[*]} (see above)" >&2
    exit 1
  fi
  if $PACKAGE; then
    echo "[+] === package ==="
    case "$(uname -m)" in
      aarch64|arm64) exec tools/package.sh --appimage ;;
      *) exec tools/package.sh --all ;;
    esac
  fi
  echo "[+] All built: tools/package.sh --all packages them (or ./build.sh --all --package)"
  exit 0
fi

# Android: Gradle drives the NDK build of the same CMake project (android/).
if $ANDROID; then
  export ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/Sdk}"
  if [ ! -d "$ANDROID_HOME/ndk" ]; then
    echo "[!] No Android SDK/NDK in $ANDROID_HOME (see android/README.md)" >&2
    exit 1
  fi
  [ -f android/local.properties ] ||
    printf 'sdk.dir=%s\ncmake.dir=%s\n' "$ANDROID_HOME" "$(dirname "$(dirname "$(command -v cmake)")")" \
      > android/local.properties
  # DXC for the on-phone shader build (mantra_shadergen in the APK).
  tools/build_dxc_android.sh $(echo "${ASURA_ABIS:-arm64-v8a,x86_64}" | tr ',' ' ')
  # Precompiled headers record the exact mtime of every NDK header they
  # include, and clang refuses them ("has been modified since the
  # precompiled header was built") once the NDK's headers change (an NDK
  # update or reinstall), while Gradle/ninja see nothing to rebuild. A
  # fingerprint of the NDK's headers is kept with the build; when it changes,
  # every Android .pch is deleted, so ninja builds them again.
  build_root=out/build/android-gradle
  ndk_stamp=$build_root/.ndk_headers
  ndk_headers=$(find "$ANDROID_HOME"/ndk/*/toolchains/llvm/prebuilt/*/sysroot/usr/include \
      "$ANDROID_HOME"/ndk/*/toolchains/llvm/prebuilt/*/lib/clang \
      -type f -printf '%T@ %s %p\n' 2>/dev/null | sort | md5sum | cut -d' ' -f1)
  if [ -d "$build_root" ] && [ "$(cat "$ndk_stamp" 2>/dev/null)" != "$ndk_headers" ]; then
    stale=$(find "$build_root" -name 'cmake_pch*.pch' | wc -l)
    if [ "$stale" -gt 0 ]; then
      echo "[+] The NDK's headers changed: removing $stale precompiled headers"
      find "$build_root" -name 'cmake_pch*.pch' -delete
    fi
  fi
  mkdir -p "$build_root"
  echo "$ndk_headers" > "$ndk_stamp"
  task=assembleRelease
  [ "$CONFIG" = debug ] && task=assembleDebug
  (cd android && ./gradlew ${ASURA_ABIS:+-Pasura.abis=$ASURA_ABIS} "$task")
  kind=release; [ "$task" = assembleDebug ] && kind=debug || true
  for apk in android/app/build/outputs/apk/$kind/app-*-$kind.apk; do
    echo "[+] APK: $apk ($(du -h "$apk" | cut -f1))"
  done
  $PACKAGE && exec tools/package.sh --android
  echo "[+] tools/package.sh --android copies them to out/package/ with checksums"
  exit 0
fi

PRESET="linux-amd64-$CONFIG"
# Building on an ARM64 Linux machine itself: the native ARM64 preset, with
# the codegen tool built for this machine (no x86-64 build needed).
NATIVE_ARM64=false
case "$(uname -m)" in aarch64|arm64) NATIVE_ARM64=true ;; esac
if $NATIVE_ARM64 && ! $WINDOWS; then
  if $ARM64; then
    echo "[!] This machine is ARM64 already: run ./build.sh without --arm64" >&2
    exit 1
  fi
  PRESET="linux-arm64-$CONFIG"
  # DXC for the shader build (mantra_shadergen), built on this machine.
  tools/build_dxc_android.sh linux-arm64
fi
if $WINDOWS; then
  if $ARM64; then
    echo "[!] For Windows on ARM use --windows-arm64" >&2
    exit 1
  fi
  PRESET="win-amd64-$CONFIG-cross"
  $WINDOWS_ARM64 && PRESET="win-arm64-$CONFIG-cross"
  # Made for other PCs: the portable baseline, not this machine's CPU.
  PORTABLE=true
  if [ ! -d out/toolchain/xwin/sdk ]; then
    echo "[!] No Windows SDK yet: run tools/setup_windows_cross.sh first" >&2
    exit 1
  fi
  if [ ! -x thirdparty/rexglue/out/linux-amd64/rexglue ]; then
    echo "[!] The Windows build runs the Linux codegen tool: run ./build.sh first" >&2
    exit 1
  fi
fi
if $ARM64; then
  PRESET="linux-arm64-$CONFIG-cross"
  if [ ! -f out/toolchain/linux-arm64-sysroot/usr/lib/aarch64-linux-gnu/crt1.o ]; then
    echo "[!] No ARM64 sysroot yet: run tools/setup_linux_arm64_cross.sh first" >&2
    exit 1
  fi
  if [ ! -x thirdparty/rexglue/out/linux-amd64/rexglue ]; then
    echo "[!] The ARM64 build runs the x86-64 codegen tool: run ./build.sh first" >&2
    exit 1
  fi
  # DXC for the shader build (mantra_shadergen).
  tools/build_dxc_android.sh linux-arm64
fi
BUILD_DIR="$REPO_ROOT/out/build/$PRESET"
CXX="${CXX:-clang++-20}"

# --- CPU flags ---------------------------------------------------------------
cpu_has() { grep -m1 '^flags' /proc/cpuinfo | grep -qw "$1"; }

if $ARM64 || $WINDOWS_ARM64 || { $NATIVE_ARM64 && $PORTABLE && ! $WINDOWS; }; then
  # Any ARMv8 CPU (Raspberry Pi 4 and up); NEON is part of the baseline.
  CPU_FLAGS="-march=armv8-a"
elif $NATIVE_ARM64; then
  CPU_FLAGS="-mcpu=native"
elif ! $PORTABLE && echo | "$CXX" -march=native -x c++ -E - >/dev/null 2>&1; then
  CPU_FLAGS="-march=native"
else
  $PORTABLE || echo "[!] $CXX does not accept -march=native; using the portable baseline"
  CPU_FLAGS="-msse4.1"
  if $CPU_CHECK && [ -r /proc/cpuinfo ]; then
    missing=()
    for f in ssse3 sse4_1; do cpu_has "$f" || missing+=("$f"); done
    if [ ${#missing[@]} -gt 0 ]; then
      echo "[!] Your CPU lacks ${missing[*]}, required by the SDK (-msse4.1)." >&2
      echo "    Use --skip-cpu-check if the build is meant for another PC." >&2
      exit 1
    fi
  fi
fi
echo "[+] Preset: $PRESET, CPU flags: $CPU_FLAGS"

# --- Submodule ---------------------------------------------------------------
if [ ! -f thirdparty/rexglue/CMakeLists.txt ]; then
  git submodule update --init --recursive
fi

# --- Codegen -----------------------------------------------------------------
# The CMake build runs codegen itself (asura_wrath_codegen target) whenever its
# inputs change; --codegen drops the stamp to force a full re-run.
if $CODEGEN; then
  rm -f generated/default/codegen.build.stamp generated/default/codegen.stamp
fi

# --- Configure & build -------------------------------------------------------
$CLEAN && rm -rf "$BUILD_DIR"

# ccache can't reuse objects built with a precompiled header that records
# its build time: clang leaves the timestamp out with this.
[ -n "$CCACHE" ] && CPU_FLAGS="$CPU_FLAGS -Xclang -fno-pch-timestamp"

# Flag changes need a fresh configure to reach the cache.
cmake --preset "$PRESET" \
  -DCMAKE_C_FLAGS="$CPU_FLAGS" \
  -DCMAKE_CXX_FLAGS="$CPU_FLAGS" \
  -DCMAKE_C_COMPILER_LAUNCHER="$CCACHE" \
  -DCMAKE_CXX_COMPILER_LAUNCHER="$CCACHE"
cmake --build "$BUILD_DIR" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}"

if $WINDOWS; then
  echo "[+] Built: $BUILD_DIR/asura_wrath.exe"
else
  echo "[+] Built: $BUILD_DIR/asura_wrath"
fi

if $PACKAGE; then
  if $WINDOWS_ARM64; then kind=windows-arm64
  elif $WINDOWS; then kind=windows
  elif $ARM64; then kind=arm64
  else kind=linux; fi
  # A build for this CPU (-march=native) isn't one to share: package.sh says so.
  exec tools/package.sh $(package_args "$kind")
fi
