// The game's .xxx packages, unpacked once into the cache so the game reads
// them as is instead of LZX-decompressing them (with its own recompiled
// PowerPC code) on every load. Costs disk space: about 3.2 GB of packages
// become 7.6 GB.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace rex {
class Runtime;
}

namespace asura::game {

// The package at `path` as one uncompressed body the game loads as is.
bool UnpackPackage(const std::filesystem::path& path, std::vector<uint8_t>& body,
                   std::string* error);

// Writes `data` to `path` through a temporary file (no half-written copies).
bool WriteFileAtomic(const std::filesystem::path& path, const std::vector<uint8_t>& data);

// <cache>/packages: the unpacked copies and their index.
std::filesystem::path UnpackedPackagesFolder();

struct UnpackProgress {
  size_t done = 0;    // packages handled (unpacked, failed or already there)
  size_t total = 0;
  uint64_t bytes_in = 0;   // of the packages unpacked this time
  uint64_t bytes_out = 0;
  size_t failed = 0;  // kept compressed (a few use LZX blocks the reader can't decode)
};

// Unpacks every package in <game_data>/BCGame/CookedXbox360 not yet in
// `out_folder` (or changed since), on `threads` threads. `progress` is
// called from those threads (one at a time); returning false stops early.
// What is done stays done.
bool UnpackGamePackages(const std::filesystem::path& game_data,
                        const std::filesystem::path& out_folder, unsigned threads,
                        const std::function<bool(const UnpackProgress&)>& progress,
                        std::string* error);

// How many packages are unpacked and up to date, of how many.
UnpackProgress UnpackedPackagesState(const std::filesystem::path& game_data,
                                     const std::filesystem::path& out_folder);

// Puts the unpacked copies that are up to date in place of the game's
// packages. Call before the other replacements (translation, PS3 prompts),
// so theirs win, and before FixGameToc.
size_t ApplyUnpackedPackages(rex::Runtime* runtime);

}  // namespace asura::game
