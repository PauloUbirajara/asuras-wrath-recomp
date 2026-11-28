#!/usr/bin/env bash
# Cross-builds DXC (libdxcompiler.so) for Android, for the launcher's on-phone
# shader build: mantra_shadergen links it, and the APK packages it.
#
#   tools/build_dxc_android.sh [abi...]      default: arm64-v8a x86_64
#   tools/build_dxc_android.sh linux-arm64   for Linux ARM64 (./build.sh --arm64;
#                                            needs tools/setup_linux_arm64_cross.sh;
#                                            on an ARM64 machine it builds natively)
#
# The same DXC version as XenosRecomp's prebuilt dxc-bin (v1.8.2407), so a
# cache built on the phone matches one built on a computer. Everything goes
# in out/dxc/: src/ (the clone), host/ (llvm-tblgen and clang-tblgen, which
# run during the build), android-<abi>/ (the build), jniLibs/<abi>/ (the
# stripped library, where CMake and gradle take it from; linux-arm64/ for
# the Linux ARM64 one). An ABI whose
# library is already there is skipped; delete jniLibs/<abi> to rebuild it.
# About 8 minutes per ABI on 12 cores; ~2 GB per build folder.
set -euo pipefail
cd "$(dirname "$0")/.."
NATIVE_ARM64=false
case "$(uname -m)" in aarch64|arm64) NATIVE_ARM64=true ;; esac

DXC_TAG=v1.8.2407
ROOT="$PWD/out/dxc"
export ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/Sdk}"
# The NDK the app builds with (android/app/build.gradle.kts).
NDK_VERSION=$(sed -n 's/.*ndkVersion = "\(.*\)".*/\1/p' android/app/build.gradle.kts)
NDK="$ANDROID_HOME/ndk/$NDK_VERSION"
MIN_SDK=$(sed -n 's/.*minSdk = \([0-9]*\).*/\1/p' android/app/build.gradle.kts)
STRIP="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"

abis=("$@")
[ ${#abis[@]} -gt 0 ] || abis=(arm64-v8a x86_64)
lib_path() {
  if [ "$1" = linux-arm64 ]; then echo "$ROOT/linux-arm64/libdxcompiler.so"
  else echo "$ROOT/jniLibs/$1/libdxcompiler.so"; fi
}
for abi in "${abis[@]}"; do
  if [ "$abi" = linux-arm64 ]; then
    command -v llvm-strip-20 >/dev/null && STRIP_LINUX=llvm-strip-20 || STRIP_LINUX=llvm-strip
  elif [ ! -x "$STRIP" ]; then
    echo "[!] No NDK $NDK_VERSION in $ANDROID_HOME/ndk" >&2; exit 1
  fi
done

common=(-G Ninja -C "$ROOT/src/cmake/caches/PredefinedParams.cmake"
        -DCMAKE_BUILD_TYPE=Release -DHLSL_INCLUDE_TESTS=OFF -DSPIRV_BUILD_TESTS=OFF
        -DLLVM_APPEND_VC_REV=OFF)

need_build=false
for abi in "${abis[@]}"; do
  [ -f "$(lib_path "$abi")" ] || need_build=true
done
$need_build || { echo "[+] DXC: already built (${abis[*]})"; exit 0; }

if [ ! -f "$ROOT/src/CMakeLists.txt" ]; then
  echo "[*] Fetching DXC $DXC_TAG"
  mkdir -p "$ROOT"
  git clone -q --depth 1 --branch "$DXC_TAG" --recurse-submodules --shallow-submodules \
    https://github.com/microsoft/DirectXShaderCompiler.git "$ROOT/src"
fi

host_tblgen=false
for abi in "${abis[@]}"; do
  { [ "$abi" = linux-arm64 ] && $NATIVE_ARM64; } || host_tblgen=true
done
if $host_tblgen && [ ! -x "$ROOT/host/bin/clang-tblgen" ]; then
  echo "[*] DXC: host table generators"
  cmake -S "$ROOT/src" -B "$ROOT/host" "${common[@]}" \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ > "$ROOT/host-configure.log"
  ninja -j "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" -C "$ROOT/host" llvm-tblgen clang-tblgen > "$ROOT/host-build.log"
fi

for abi in "${abis[@]}"; do
  out="$(lib_path "$abi")"
  [ -f "$out" ] && continue
  if [ "$abi" = linux-arm64 ]; then
    echo "[*] DXC: Linux ARM64 (several minutes; log: out/dxc/linux-arm64-build.log)"
    if $NATIVE_ARM64; then
      # On an ARM64 machine: a plain native build (its own table generators).
      cmake -S "$ROOT/src" -B "$ROOT/build-linux-arm64" "${common[@]}" \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ > "$ROOT/linux-arm64-configure.log"
    else
    cmake -S "$ROOT/src" -B "$ROOT/build-linux-arm64" "${common[@]}" \
      -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/linux-arm64-cross.cmake" \
      -DLLVM_TABLEGEN="$ROOT/host/bin/llvm-tblgen" -DCLANG_TABLEGEN="$ROOT/host/bin/clang-tblgen" \
      -DLLVM_HOST_TRIPLE=aarch64-linux-gnu > "$ROOT/linux-arm64-configure.log"
    fi
    ninja -j "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" -C "$ROOT/build-linux-arm64" dxcompiler > "$ROOT/linux-arm64-build.log"
    mkdir -p "$(dirname "$out")"
    "$STRIP_LINUX" -o "$out" "$ROOT/build-linux-arm64/lib/libdxcompiler.so"
    echo "[+] $out ($(du -h "$out" | cut -f1))"
    continue
  fi
  case "$abi" in
    arm64-v8a) triple=aarch64-linux-android ;;
    x86_64) triple=x86_64-linux-android ;;
    *) echo "[!] Unsupported ABI $abi" >&2; exit 1 ;;
  esac
  echo "[*] DXC: $abi (several minutes; log: out/dxc/android-$abi-build.log)"
  cmake -S "$ROOT/src" -B "$ROOT/android-$abi" "${common[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="$abi" -DANDROID_PLATFORM="android-$MIN_SDK" -DANDROID_STL=c++_shared \
    -DLLVM_TABLEGEN="$ROOT/host/bin/llvm-tblgen" -DCLANG_TABLEGEN="$ROOT/host/bin/clang-tblgen" \
    -DLLVM_HOST_TRIPLE="$triple" > "$ROOT/android-$abi-configure.log"
  ninja -j "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" -C "$ROOT/android-$abi" dxcompiler > "$ROOT/android-$abi-build.log"
  mkdir -p "$(dirname "$out")"
  "$STRIP" -o "$out" "$ROOT/android-$abi/lib/libdxcompiler.so"
  echo "[+] $out ($(du -h "$out" | cut -f1))"
done
