#!/usr/bin/env bash
# Sets up building for Linux ARM64 (aarch64) on a Linux x86-64 PC
# (./build.sh --arm64): downloads Ubuntu 24.04's arm64 packages for the C/C++
# runtime and the libraries SDL builds against (X11, Wayland, audio, ...)
# and unpacks them into out/toolchain/linux-arm64-sysroot. No root needed:
# apt runs with its own folders under out/toolchain/apt-arm64.
#
#   tools/setup_linux_arm64_cross.sh          ~200 MB download, ~1 GB unpacked
#
# The build then needs glibc 2.39 or later on the ARM64 machine (Ubuntu 24.04,
# Debian 13, Fedora 40, ...). Also needed here (Ubuntu/Debian packages):
# clang-20, lld-20, cmake, ninja-build, pkg-config, wayland-scanner
# (libwayland-bin), glslc, apt and the Ubuntu archive keyring.
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIR="$REPO_ROOT/out/toolchain"
SYSROOT="$DIR/linux-arm64-sysroot"
APT="$DIR/apt-arm64"
RELEASE=noble
MIRROR="${ASURA_ARM64_MIRROR:-http://ports.ubuntu.com/ubuntu-ports}"
KEYRING="${ASURA_ARM64_KEYRING:-/usr/share/keyrings/ubuntu-archive-keyring.gpg}"
case "${1:-}" in
  -h|--help) sed -n '2,13p' "$0"; exit 0 ;;
  "") ;;
  *) echo "[!] Unknown argument: $1" >&2; exit 1 ;;
esac
[ -f "$KEYRING" ] || { echo "[!] No Ubuntu archive keyring at $KEYRING (package ubuntu-keyring)" >&2; exit 1; }

# The C/C++ runtime, and the -dev packages behind what the x86-64 build
# finds (SDL's video/audio/input backends, fontconfig/freetype).
PACKAGES=(
  libc6-dev libstdc++-14-dev libgcc-14-dev linux-libc-dev
  libx11-dev libx11-xcb-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev
  libxss-dev libxfixes-dev libxtst-dev libxkbcommon-dev
  libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libgles-dev
  libdrm-dev libgbm-dev
  libasound2-dev libpulse-dev libpipewire-0.3-dev libjack-jackd2-dev libsndio-dev
  libdbus-1-dev libibus-1.0-dev libudev-dev libusb-1.0-0-dev liburing-dev
  libfreetype-dev libfontconfig-dev libunwind-dev
)

mkdir -p "$APT"/{etc/apt.conf.d,etc/preferences.d,etc/trusted.gpg.d,state/lists/partial,cache/archives/partial}
: > "$APT/state/status"
cat > "$APT/etc/sources.list" <<EOF
deb [arch=arm64 signed-by=$KEYRING] $MIRROR $RELEASE main universe
deb [arch=arm64 signed-by=$KEYRING] $MIRROR $RELEASE-updates main universe
deb [arch=arm64 signed-by=$KEYRING] $MIRROR $RELEASE-security main universe
EOF
apt_opts=(
  -o APT::Architecture=arm64 -o APT::Architectures::=arm64
  -o Dir::Etc="$APT/etc" -o Dir::Etc::SourceList="$APT/etc/sources.list"
  -o Dir::Etc::SourceParts=/dev/null -o Dir::Etc::Parts="$APT/etc/apt.conf.d"
  -o Dir::Etc::PreferencesParts="$APT/etc/preferences.d"
  -o Dir::State="$APT/state" -o Dir::State::status="$APT/state/status"
  -o Dir::Cache="$APT/cache" -o Debug::NoLocking=1
  -o APT::Install-Recommends=false -o APT::Get::AllowUnauthenticated=false
)
echo "[+] Ubuntu $RELEASE arm64: package lists"
apt-get "${apt_opts[@]}" -qq update
echo "[+] Downloading ${#PACKAGES[@]} packages and their dependencies"
apt-get "${apt_opts[@]}" -qq -y --download-only install "${PACKAGES[@]}"

echo "[+] Unpacking into $SYSROOT"
rm -rf "$SYSROOT"
mkdir -p "$SYSROOT"
for deb in "$APT"/cache/archives/*.deb; do
  dpkg-deb -x "$deb" "$SYSROOT"
done
# Merged /usr: some packages still install to /lib.
for d in lib bin sbin; do
  if [ -d "$SYSROOT/$d" ] && [ ! -L "$SYSROOT/$d" ]; then
    mkdir -p "$SYSROOT/usr/$d"
    cp -a "$SYSROOT/$d/." "$SYSROOT/usr/$d/"
    rm -rf "${SYSROOT:?}/$d"
  fi
  [ -e "$SYSROOT/$d" ] || ln -s "usr/$d" "$SYSROOT/$d"
done
# Absolute symlinks (libfoo.so -> /lib/aarch64-linux-gnu/libfoo.so.1) point
# into the host: make them relative to the sysroot.
find "$SYSROOT" -type l | while read -r link; do
  target=$(readlink "$link")
  case "$target" in
    /*) ln -sfn "$(realpath -m --relative-to="$(dirname "$link")" "$SYSROOT$target")" "$link" ;;
  esac
done
echo "[+] Linux ARM64 sysroot ready ($(du -sh "$SYSROOT" | cut -f1)); next: ./build.sh --arm64"
