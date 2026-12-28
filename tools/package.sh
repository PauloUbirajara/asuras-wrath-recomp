#!/usr/bin/env bash
# Packages a built game for players: a .tar.gz of the binaries, plus an
# AppImage when appimagetool is available.
#
#   tools/package.sh                 package out/build/linux-amd64-release
#   tools/package.sh --appimage      also build an AppImage, with appimagetool
#                                    from APPIMAGETOOL=<path>, PATH, or
#                                    ../appimagetool/appimagetool next to the repo
#                                    (APPIMAGE_RUNTIME=<file> for an offline
#                                    runtime; otherwise appimagetool fetches it).
#                                    On x86-64 this also packages the Linux ARM64
#                                    build (./build.sh --arm64): its .tar.gz and
#                                    AppImage (APPIMAGE_RUNTIME_AARCH64=<file>
#                                    for its offline runtime); --no-arm64 skips it
#   tools/package.sh --build-dir D   package another build directory
#   tools/package.sh --no-strip      keep symbols (for profiling)
#   tools/package.sh --version V     name the files with V (default: the git tag
#                                    on HEAD without its "v", else the commit)
#   tools/package.sh --clean         delete earlier packages in out/package first
#   tools/package.sh --windows       package the Windows build made on Linux
#                                    (./build.sh --windows) as a .zip and a
#                                    single-file .exe instead; on
#                                    x86-64 also the Windows ARM64 one
#                                    (./build.sh --windows-arm64); --no-arm64 skips it
#   tools/package.sh --windows-arm64 only the Windows ARM64 .zip
#   tools/package.sh --arm64         package the Linux ARM64 build made on Linux
#                                    (./build.sh --arm64); --appimage works too
#   tools/package.sh --android       the APKs from ./build.sh --android instead
#                                    (universal, arm64-v8a, x86_64)
#   tools/package.sh --all           all of them: Linux .tar.gz + AppImage (x86-64
#                                    and ARM64), Windows .zips (x64 and ARM64) and the APKs (each from its
#                                    existing build; one missing is reported and
#                                    the others are still made)
#
# Writes out/package/asuras-wrath-recomp-<version>-linux-x86_64.tar.gz (and
# .AppImage) plus SHA256SUMS-linux (SHA256SUMS-windows, SHA256SUMS-windows-arm64,
# SHA256SUMS-android for the others); the staging folders are removed afterwards.
#
# The default build is tuned for your CPU (-march=native) and may crash on
# other CPUs: build with ./build.sh --portable first for a package to share.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$REPO_ROOT/out/build/linux-amd64-release"
APPIMAGE=false
STRIP=true
CLEAN=false
WINDOWS=false
WIN_ARM64=false
ANDROID=false
ARM64=false
NO_ARM64=false
ALL=false
PASS=()  # options handed to each package of --all
BUILD_DIR_SET=false
VERSION=""
while [ $# -gt 0 ]; do
  case "$1" in
    --appimage) APPIMAGE=true ;;
    --no-strip) STRIP=false; PASS+=(--no-strip) ;;
    --build-dir) BUILD_DIR="$(cd "$2" && pwd)"; BUILD_DIR_SET=true; shift ;;
    --windows) WINDOWS=true ;;
    --windows-arm64) WINDOWS=true; WIN_ARM64=true ;;
    --android) ANDROID=true ;;
    --arm64) ARM64=true ;;
    --no-arm64) NO_ARM64=true ;;
    --all) ALL=true ;;
    --version) VERSION="$2"; shift ;;
    --clean) CLEAN=true ;;
    -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
    *) echo "[!] Unknown argument: $1" >&2; exit 1 ;;
  esac
  shift
done

NAME=asuras-wrath-recomp
if [ -z "$VERSION" ]; then
  VERSION="$(git -C "$REPO_ROOT" describe --tags --exact-match 2>/dev/null || true)"
  VERSION="${VERSION#v}"
  [ -n "$VERSION" ] || VERSION="$(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo dev)"
fi
if $ALL && { $WINDOWS || $ANDROID || $ARM64 || $APPIMAGE || $BUILD_DIR_SET; }; then
  echo "[!] --all makes every package: drop --windows, --android, --arm64, --appimage and --build-dir" >&2
  exit 1
fi
if [ -z "${ASURA_PACKAGE_ALL:-}" ] &&
  [ -n "$(git -C "$REPO_ROOT" status --porcelain --untracked-files=no --ignore-submodules 2>/dev/null)" ]; then
  echo "[!] The checkout has uncommitted changes: the package is not exactly $VERSION."
fi
OUT="$REPO_ROOT/out/package"
WORK="$OUT/.work.$$"  # staging, removed at the end (one per run: runs can overlap)
STAGE="$WORK/$NAME"
ARCH=x86_64
STRIP_TOOL=strip
case "$(uname -m)" in
  aarch64|arm64)
    # On an ARM64 machine: its native build (./build.sh there).
    if ! $WINDOWS && ! $ANDROID && ! $ALL; then
      ARCH=aarch64
      $BUILD_DIR_SET || BUILD_DIR="$REPO_ROOT/out/build/linux-arm64-release"
    fi ;;
esac
if $ARM64; then
  ARCH=aarch64
  $BUILD_DIR_SET || BUILD_DIR="$REPO_ROOT/out/build/linux-arm64-release-cross"
  STRIP_TOOL=$(command -v llvm-strip-20 || command -v llvm-strip || echo strip)
fi
BASE="$NAME-$VERSION-linux-$ARCH"
$CLEAN && rm -rf "$OUT"
mkdir -p "$OUT"

# --- All (Linux, Windows, Android) ------------------------------------------------
# One run of this script per package, all with the same version.
if $ALL; then
  failed=()
  for kind in linux arm64 windows windows-arm64 android; do
    echo "[+] --- $kind ---"
    case "$kind" in
      linux) args=(--appimage) ;;
      arm64) args=(--arm64 --appimage) ;;
      *) args=(--$kind) ;;
    esac
    ASURA_PACKAGE_ALL=1 "$0" --version "$VERSION" "${PASS[@]}" "${args[@]}" || failed+=("$kind")
  done
  if [ ${#failed[@]} -gt 0 ]; then
    echo "[!] Not packaged: ${failed[*]} (see above)" >&2
    exit 1
  fi
  echo "[+] All packages in $OUT"
  exit 0
fi

trap 'rm -rf "$WORK"' EXIT

# check_fresh <build output> <rebuild hint> [more source paths]: fails when a
# source file is newer than the output (a build made before the last changes
# would be packaged under the new version's name).
check_fresh() {
  local newer
  newer="$(cd "$REPO_ROOT" && find src assets CMakeLists.txt $([ -f .env ] && echo .env) "${@:3}" -type f -newer "$1" \
    -not -path '*/build/*' -not -path '*/.gradle/*' -print -quit 2>/dev/null)"
  if [ -n "$newer" ]; then
    echo "[!] $1 is older than $newer: rebuild first ($2)" >&2
    exit 1
  fi
}

# --- Android (.apk) ---------------------------------------------------------------
# Gradle already packs and signs them: copied under the package names.
if $ANDROID; then
  APK_DIR="$REPO_ROOT/android/app/build/outputs/apk/release"
  apks=("$APK_DIR"/app-*-release.apk)
  [ -e "${apks[0]}" ] || { echo "[!] No APKs in $APK_DIR (run ./build.sh --android)" >&2; exit 1; }
  for apk in "${apks[@]}"; do check_fresh "$apk" "./build.sh --android" android/app/src android/app/build.gradle.kts; done
  names=()
  for apk in "${apks[@]}"; do
    abi=${apk##*/app-}; abi=${abi%-release.apk}
    dest="$NAME-$VERSION-android-$abi.apk"
    cp "$apk" "$OUT/$dest"
    names+=("$dest")
    echo "[+] $OUT/$dest ($(du -h "$OUT/$dest" | cut -f1))"
  done
  (cd "$OUT" && sha256sum "${names[@]}" > "SHA256SUMS-android")
  echo "[+] $OUT/SHA256SUMS-android"
  exit 0
fi

# --- Windows (.zip) ---------------------------------------------------------------
if $WINDOWS; then
  if $WIN_ARM64; then
    WIN_PRESET=win-arm64-release-cross WIN_ARCH=arm64 WIN_LABEL=ARM64 WIN_BUILD="./build.sh --windows-arm64"
    SUMS=SHA256SUMS-windows-arm64
  else
    WIN_PRESET=win-amd64-release-cross WIN_ARCH=x86_64 WIN_LABEL=x64 WIN_BUILD="./build.sh --windows"
    SUMS=SHA256SUMS-windows
  fi
  $BUILD_DIR_SET || BUILD_DIR="$REPO_ROOT/out/build/$WIN_PRESET"
  BASE="$NAME-$VERSION-windows-$WIN_ARCH"
  [ -f "$BUILD_DIR/asura_wrath.exe" ] || { echo "[!] No build in $BUILD_DIR (run $WIN_BUILD)" >&2; exit 1; }
  check_fresh "$BUILD_DIR/asura_wrath.exe" "$WIN_BUILD"
  if grep -q -- "-march=native" "$BUILD_DIR/CMakeCache.txt" 2>/dev/null; then
    echo "[!] $BUILD_DIR was built for your CPU (-march=native): the package may not"
    echo "    run on other CPUs. Build it again with $WIN_BUILD (now always portable)."
  fi
  rm -rf "$STAGE"
  mkdir -p "$STAGE"
  for f in asura_wrath.exe rexruntime.dll rexgpu-mantra.dll mantra_shadergen.exe dxcompiler.dll dxil.dll; do
    [ -e "$BUILD_DIR/$f" ] || { echo "[!] Missing $BUILD_DIR/$f" >&2; exit 1; }
    cp -L "$BUILD_DIR/$f" "$STAGE/"
  done
  # Any other DLL staged next to the executable (SDL3).
  # (rexgpu-xenos.dll: left over from builds before it was dropped.)
  for f in "$BUILD_DIR"/*.dll; do
    [ "$(basename "$f")" = rexgpu-xenos.dll ] && continue
    [ -e "$STAGE/$(basename "$f")" ] || cp -L "$f" "$STAGE/"
  done
  cp -r "$REPO_ROOT/assets" "$STAGE/assets"
  # RecompLauncher reads it next to the executable (src/ui/recomp_launcher.h).
  cp "$REPO_ROOT/recomplauncher.json" "$STAGE/"
  sed -e "s/@LABEL@/$WIN_LABEL/g" -e "s/@REDIST@/${WIN_LABEL,,}/g" -e 's/$/\r/' \
    > "$STAGE/README.txt" <<'TXT'
Asura's Wrath Recompiled (Windows @LABEL@)

You need your own copy of the game, extracted (or drop the .iso on the
launcher window to extract it).

Start asura_wrath.exe. In the launcher:
  Game data > Folders  the game folder (the extracted folder, with default.xex),
                       or drop the .iso on the window to extract it
  Game data > Shaders  Build, once (about 10 minutes)
  Play

Needs Windows 10 or 11 (@LABEL@) and a GPU with Vulkan 1.1 or newer (keep the
AMD, NVIDIA, Intel or Qualcomm driver up to date).
If it says MSVCP140.dll or VCRUNTIME140.dll is missing, install the Microsoft
Visual C++ Redistributable (@LABEL@): https://aka.ms/vs/17/release/vc_redist.@REDIST@.exe
Files: everything the game makes (saves, shader and pipeline caches in cache\,
logs in logs\) goes in Documents\asura_wrath_recomp, or the folder chosen in
Game data > Folders > Files folder.
To skip the launcher: Settings > System > Start the game directly (Esc in game
still opens it; --launcher shows it once), or --launcher=false.
TXT
  ZIP="$OUT/$BASE.zip"
  rm -f "$ZIP"
  (cd "$WORK" && zip -qr9 "$ZIP" "$NAME")
  echo "[+] $ZIP ($(du -h "$ZIP" | cut -f1))"
  # The same files as one .exe (tools/winpack: unpacks itself on first start).
  SFX="$OUT/$BASE.exe"
  if [ -f "$BUILD_DIR/asura_wrath_sfx.exe" ]; then
    python3 -I "$REPO_ROOT/tools/winpack/make_sfx.py" "$BUILD_DIR/asura_wrath_sfx.exe" "$STAGE" "$SFX"
    (cd "$OUT" && sha256sum "$BASE.zip" "$BASE.exe" > "$SUMS")
  else
    echo "[!] No $BUILD_DIR/asura_wrath_sfx.exe: no single-file .exe (run $WIN_BUILD)" >&2
    (cd "$OUT" && sha256sum "$BASE.zip" > "$SUMS")
  fi
  echo "[+] $OUT/$SUMS"
  # --windows on x86-64: the ARM64 zip too, by a second run of this script.
  if ! $WIN_ARM64 && [ "$(uname -m)" = x86_64 ] && ! $NO_ARM64 && ! $BUILD_DIR_SET &&
    [ -z "${ASURA_PACKAGE_ALL:-}" ]; then
    echo "[+] --- Windows ARM64 ---"
    rm -rf "$WORK"
    if ! ASURA_PACKAGE_ALL=1 "$0" --windows-arm64 --version "$VERSION" "${PASS[@]}"; then
      echo "[!] The x64 zip is made; the ARM64 one is not (see above, or --no-arm64)" >&2
      exit 1
    fi
  fi
  exit 0
fi

if $ARM64; then
  [ -x "$BUILD_DIR/asura_wrath" ] || { echo "[!] No build in $BUILD_DIR (run ./build.sh --arm64)" >&2; exit 1; }
  check_fresh "$BUILD_DIR/asura_wrath" "./build.sh --arm64"
fi
[ -x "$BUILD_DIR/asura_wrath" ] || { echo "[!] No build in $BUILD_DIR (run ./build.sh)" >&2; exit 1; }
if grep -q -- "-march=native" "$BUILD_DIR/CMakeCache.txt" 2>/dev/null; then
  echo "[!] $BUILD_DIR was built for your CPU (-march=native): the package may not"
  echo "    run on other CPUs. Use ./build.sh --portable for a package to share."
fi

# --- Stage ---------------------------------------------------------------------
rm -rf "$STAGE"
mkdir -p "$STAGE"
FILES=(asura_wrath librexruntime.so librexgpu-mantra.so mantra_shadergen libdxcompiler.so)
for f in "${FILES[@]}"; do
  [ -e "$BUILD_DIR/$f" ] || { echo "[!] Missing $BUILD_DIR/$f" >&2; exit 1; }
  cp -L "$BUILD_DIR/$f" "$STAGE/"
done
cp -r "$REPO_ROOT/assets" "$STAGE/assets"
# RecompLauncher reads it next to the executable (src/ui/recomp_launcher.h).
cp "$REPO_ROOT/recomplauncher.json" "$STAGE/"
cat > "$STAGE/README.txt" <<TXT
Asura's Wrath Recompiled (Linux $ARCH)

You need your own copy of the game, extracted:
    extract-xiso -x asura_wrath.iso -d extracted

Start ./asura_wrath (or the .AppImage). In the launcher:
  Game data > Folders  the game folder (the extracted folder, with default.xex),
                       or drop the .iso on the window to extract it
  Game data > Shaders  Build, once (about 10 minutes)
  Play

Needs glibc 2.38+ (Ubuntu 24.04, Fedora 39, Arch or newer) and a GPU with
Vulkan 1.1 or newer (Mesa 23+ or NVIDIA 535+ recommended).
Files: everything the game makes (saves, shader and pipeline caches in
cache/, logs in logs/) goes in ~/.local/share/asura_wrath_recomp, or the folder
chosen in Game data > Folders > Files folder.
To skip the launcher: Settings > System > Start the game directly (Esc in game
still opens it; --launcher shows it once), or --launcher=false.
TXT
# Libraries are found through RUNPATH $ORIGIN; drop build-tree entries.
if command -v patchelf >/dev/null; then
  patchelf --set-rpath '$ORIGIN' "$STAGE/mantra_shadergen"
fi
if $STRIP; then
  for f in "$STAGE"/asura_wrath "$STAGE"/mantra_shadergen "$STAGE"/*.so; do
    [ "$(basename "$f")" = libdxcompiler.so ] && continue  # prebuilt
    "$STRIP_TOOL" --strip-unneeded "$f"
  done
fi

# --- tar.gz --------------------------------------------------------------------
TARBALL="$OUT/$BASE.tar.gz"
tar -C "$WORK" -czf "$TARBALL" "$NAME"
echo "[+] $TARBALL ($(du -h "$TARBALL" | cut -f1))"

# --- AppImage ------------------------------------------------------------------
if $APPIMAGE; then
  TOOL="${APPIMAGETOOL:-$(command -v appimagetool || true)}"
  [ -z "$TOOL" ] && [ -f "$REPO_ROOT/../appimagetool/appimagetool" ] &&
    TOOL="$REPO_ROOT/../appimagetool/appimagetool"
  if [ -z "$TOOL" ]; then
    echo "[!] appimagetool not found: put it on PATH or set APPIMAGETOOL=<path>" >&2
    exit 1
  fi
  if [ ! -x "$TOOL" ]; then
    # Readable but not executable (e.g. owned by root): run a copy.
    mkdir -p "$REPO_ROOT/out/tools"
    cp "$TOOL" "$REPO_ROOT/out/tools/appimagetool"
    chmod +x "$REPO_ROOT/out/tools/appimagetool"
    TOOL="$REPO_ROOT/out/tools/appimagetool"
  fi
  # appimagetool is an AppImage itself: run it without FUSE.
  export APPIMAGE_EXTRACT_AND_RUN=1
  RUNTIME_ARGS=()
  [ -n "${APPIMAGE_RUNTIME:-}" ] && RUNTIME_ARGS=(--runtime-file "$APPIMAGE_RUNTIME")
  APPDIR="$WORK/AppDir"
  rm -rf "$APPDIR"
  mkdir -p "$APPDIR/usr/bin"
  cp -r "$STAGE"/. "$APPDIR/usr/bin/"
  # RecompLauncher reads /recomplauncher.json in the AppImage without running it.
  cp "$REPO_ROOT/recomplauncher.json" "$APPDIR/"
  cat > "$APPDIR/AppRun" <<'SH'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
exec "$HERE/usr/bin/asura_wrath" "$@"
SH
  chmod +x "$APPDIR/AppRun"
  cat > "$APPDIR/asura_wrath_recomp.desktop" <<'TXT'
[Desktop Entry]
Type=Application
Name=Asura's Wrath Recompiled
Comment=Asura's Wrath (Xbox 360), statically recompiled
Exec=asura_wrath
Icon=asura_wrath_recomp
Categories=Game;
Terminal=false
TXT
  # Placeholder icon (assets/ui/icon.png replaces it when present).
  if [ -f "$REPO_ROOT/assets/ui/icon.png" ]; then
    cp "$REPO_ROOT/assets/ui/icon.png" "$APPDIR/asura_wrath_recomp.png"
  else
    cat > "$APPDIR/asura_wrath_recomp.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">
  <rect width="256" height="256" rx="36" fill="#1b1a1c"/>
  <path d="M128 34 L214 222 H176 L158 180 H98 L80 222 H42 Z M128 96 L108 148 H148 Z" fill="#e9e4dc"/>
  <rect x="40" y="200" width="176" height="10" fill="#cc5530"/>
</svg>
SVG
  fi
  APPIMAGE_FILE="$OUT/$BASE.AppImage"
  ARCH=$ARCH "$TOOL" --no-appstream "${RUNTIME_ARGS[@]}" "$APPDIR" "$APPIMAGE_FILE"
  echo "[+] $APPIMAGE_FILE ($(du -h "$APPIMAGE_FILE" | cut -f1))"
fi

# --- Checksums -----------------------------------------------------------------
(cd "$OUT" && sha256sum "$BASE".tar.gz $([ -f "$BASE.AppImage" ] && echo "$BASE.AppImage") > "SHA256SUMS-linux$([ "$ARCH" = aarch64 ] && echo -aarch64)")
echo "[+] $OUT/SHA256SUMS-linux$([ "$ARCH" = aarch64 ] && echo -aarch64)"

# --- Linux ARM64 too (--appimage on x86-64) --------------------------------------
# The same packages of the ARM64 cross build, by a second run of this script.
if $APPIMAGE && [ "$ARCH" = x86_64 ] && ! $NO_ARM64 && ! $BUILD_DIR_SET &&
  [ -z "${ASURA_PACKAGE_ALL:-}" ]; then
  echo "[+] --- Linux ARM64 ---"
  rm -rf "$WORK"  # this run's staging: the next run makes its own
  if ! APPIMAGE_RUNTIME="${APPIMAGE_RUNTIME_AARCH64:-}" ASURA_PACKAGE_ALL=1 \
    "$0" --arm64 --appimage --version "$VERSION" "${PASS[@]}"; then
    echo "[!] The x86-64 packages are made; the ARM64 ones are not (see above, or --no-arm64)" >&2
    exit 1
  fi
fi
