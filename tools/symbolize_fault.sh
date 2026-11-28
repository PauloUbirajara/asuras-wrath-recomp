#!/usr/bin/env bash
# Turns the "module+0xOFFSET" addresses of a game log's "Unhandled fault"
# report (src/debug/fault_report.cpp) into function names, using the
# unstripped binaries of a local build of the same commit.
#
#   tools/symbolize_fault.sh <game log> [build dir]
#
# The build dir defaults to the one matching the log's platform line
# (out/build/android-arm64, linux-arm64-release-cross or linux-amd64-release).
# Recompiled guest functions are named after their guest address (sub_82XXXXXX).
set -euo pipefail
cd "$(dirname "$0")/.."
log=${1:?usage: tools/symbolize_fault.sh <game log> [build dir]}
dir=${2:-}
if [ -z "$dir" ]; then
  if grep -q "(Android arm64)" "$log"; then dir=out/build/android-arm64
  elif grep -q "(Linux arm64)\|aarch64" "$log"; then dir=out/build/linux-arm64-release-cross
  else dir=out/build/linux-amd64-release; fi
fi
a2l=$(command -v llvm-addr2line || ls ~/Android/Sdk/ndk/*/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-addr2line 2>/dev/null | tail -1 || true)
[ -n "$a2l" ] || a2l=addr2line
grep -E "Unhandled fault|\]   (#[0-9]+|lr|guest)" "$log" | while IFS= read -r line; do
  echo "$line"
  where=$(grep -oE "[A-Za-z0-9_.-]+\+0x[0-9A-F]+" <<<"$line" | head -1 || true)
  [ -n "$where" ] || continue
  module=${where%%+*}
  offset=${where#*+}
  file=$(find "$dir" -maxdepth 3 -name "$module" -type f 2>/dev/null | head -1)
  [ -n "$file" ] || continue
  echo "      -> $("$a2l" -f -C -e "$file" "$offset" | head -1)"
done
