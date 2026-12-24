#!/usr/bin/env python3
"""Writes assets/game_check/reference.txt: the SHA-1 and size of every game
file the recomp reads (default.xex and BCGame/), from a known-good copy of
the disc, for the game file check (src/game/game_check.cpp). Hashes only:
no game data is shipped.

    tools/make_game_reference.py <extracted game folder> [out file]
"""
import hashlib
import os
import sys

def main():
    root = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        os.path.dirname(__file__), "..", "assets", "game_check", "reference.txt")
    files = [os.path.join(root, "default.xex")]
    for base, dirs, names in os.walk(os.path.join(root, "BCGame")):
        dirs.sort()
        files += [os.path.join(base, n) for n in sorted(names)]
    lines = []
    for path in files:
        h = hashlib.sha1()
        with open(path, "rb") as f:
            while chunk := f.read(1 << 20):
                h.update(chunk)
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        lines.append(f"{h.hexdigest()} {os.path.getsize(path)} {rel}\n")
    with open(out, "w", newline="\n") as f:
        f.write("# Asura's Wrath (World), Xbox 360 disc: SHA-1, size in bytes, path from the\n"
                "# disc root. Made by tools/make_game_reference.py; read by src/game/game_check.cpp.\n")
        f.writelines(lines)
    print(f"{len(lines)} files -> {out}")

main()
