#!/usr/bin/env python3
"""Single-file Windows build: appends a folder's files to sfx_stub.exe.

  make_sfx.py <sfx_stub.exe> <folder> <out.exe>

The folder is what the Windows .zip holds (asura_wrath.exe, its DLLs, the
shader tool, assets/...). Files are zlib-compressed; the format is described
in sfx_stub.cpp. The version key is a hash of the contents, so a changed
build unpacks into a new folder and an unchanged one reuses the old.
"""
import hashlib
import os
import struct
import sys
import zlib

TRAILER_MAGIC = b"ASWRSFX1"
PAYLOAD_MAGIC = b"ASWRPAK1"
INDEX_LIMIT = 1 << 20  # sfx_stub.cpp reads at most this much for the index
# Already compressed: stored as they are.
STORED = {".png", ".jpg", ".ogg", ".mp4", ".bik", ".zip", ".gz"}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    stub_path, folder, out_path = sys.argv[1:]
    files = []
    for root, dirs, names in os.walk(folder):
        dirs.sort()
        for name in sorted(names):
            full = os.path.join(root, name)
            rel = os.path.relpath(full, folder).replace(os.sep, "/")
            files.append((rel, full))
    if not any(rel == "asura_wrath.exe" for rel, _ in files):
        sys.exit(f"[!] {folder} has no asura_wrath.exe")

    digest = hashlib.sha256()
    blobs = []
    for rel, full in files:
        with open(full, "rb") as f:
            data = f.read()
        digest.update(rel.encode() + b"\0" + struct.pack("<Q", len(data)) + data)
        if os.path.splitext(rel)[1].lower() in STORED:
            blobs.append((rel, data, len(data), 0))
        else:
            packed = zlib.compress(data, 9)
            if len(packed) < len(data):
                blobs.append((rel, packed, len(data), 1))
            else:
                blobs.append((rel, data, len(data), 0))
    key = digest.hexdigest()[:16].encode()

    index_size = 8 + 16 + 4 + sum(2 + len(rel.encode()) + 8 * 3 + 1 for rel, *_ in blobs)
    if index_size > INDEX_LIMIT:
        sys.exit(f"[!] index of {index_size} bytes is over the stub's {INDEX_LIMIT}")
    index = [PAYLOAD_MAGIC, key, struct.pack("<I", len(blobs))]
    offset = index_size
    for rel, stored, size, method in blobs:
        name = rel.encode()
        index.append(struct.pack("<H", len(name)) + name)
        index.append(struct.pack("<QQQB", offset, len(stored), size, method))
        offset += len(stored)
    index = b"".join(index)
    assert len(index) == index_size

    with open(stub_path, "rb") as f:
        stub = f.read()
    payload_size = offset
    with open(out_path + ".tmp", "wb") as out:
        out.write(stub)
        out.write(index)
        for _, stored, _, _ in blobs:
            out.write(stored)
        out.write(struct.pack("<QQ", len(stub), payload_size) + TRAILER_MAGIC)
    os.replace(out_path + ".tmp", out_path)
    total = sum(size for _, _, size, _ in blobs)
    print(f"[+] {out_path}: {len(blobs)} files, {total / 1048576:.1f} MB unpacked, "
          f"{os.path.getsize(out_path) / 1048576:.1f} MB, version {key.decode()}")


if __name__ == "__main__":
    main()
