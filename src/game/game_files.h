// Gives the game other copies of some of its files, one file at a time.
//
// The SDK's VFS opens a file by resolving its folder, then looking the name
// up among the folder's entries, so a symbolic link to a single file is never
// used. Instead the folder's entry for the file is swapped with the entry of
// the copy (in a folder of ours, mounted as a device): the game's listing then
// holds the copy's entry, which opens the copy. No host symlinks are needed
// (Android's shared storage has none).
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace rex {
class Runtime;
}

namespace asura::game {

// Mounts `host_folder` as `device` ("\\Device\\Asura...") and puts each of
// `names` (files in host_folder) in place of the game's file of the same name
// in `game_folder` (relative to d:, e.g. "BCGame\\Movies"). Returns how many
// were replaced. Call once per device, before the game opens the files.
size_t ReplaceGameFiles(rex::Runtime* runtime, const char* device,
                        const std::filesystem::path& host_folder, const std::string& game_folder,
                        const std::vector<std::string>& names);

// Puts each file in `host_folder` in place of the file of the same name in
// the VFS folder `vfs_folder` (a full path, "\\Device\\Content\\1\\DLC\\..."),
// whatever device it is on: the new entry belongs to that folder's device
// (a host path device) and opens our file. For folders mounted while the
// game runs (downloadable content). Returns how many were replaced.
size_t ReplaceFilesInFolder(rex::Runtime* runtime, const std::string& vfs_folder,
                            const std::filesystem::path& host_folder);

// Calls `handler` each time the game mounts a content package (downloadable
// content): `device_path` is its VFS device ("\\Device\\Content\\1\\"),
// `package_path` its host folder. The SDK keeps one callback: every user goes
// through here, and the handlers run in the order they were added.
void OnContentMounted(
    std::function<void(const std::string& device_path, const std::filesystem::path& package_path)>
        handler);

// The game reads its packages by the sizes in BCGame\Xbox360TOC.txt, and an
// async read past the listed size never completes (the game stalls while
// loading). Call after all ReplaceGameFiles: if a copy's size differs from
// the TOC's, a corrected copy of the TOC (in the cache folder) replaces it.
void FixGameToc(rex::Runtime* runtime);

}  // namespace asura::game
