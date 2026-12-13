#include "translation.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/xam/content_manager.h>

#include "../ui/game_assets.h"
#include "../ui/translation.h"
#include "game_files.h"
#include "package_unpack.h"

namespace asura::game {
namespace {

namespace fs = std::filesystem;

// The packages named in the translation's english_frames.txt (one file name a
// line) have Flash movies that pick their pictures by the game's language: a
// sprite's frames labelled INT, JPN, FRA, ITA, DEU and ESN, shown with
// gotoAndStop(gameLanguage) (the battle banners: Now!, Fight Your Rival!,
// MISSION CLEARED!). Copies of the game's own (unpacked, labels INT and ESN
// swapped) are built in the cache, so the game, running in Spanish, shows the
// English frames. Nothing of the game's goes in the translation itself.
std::vector<std::string> EnglishFramePackages(const fs::path& dir) {
  std::vector<std::string> names;
  std::ifstream in(dir / "english_frames.txt");
  for (std::string line; std::getline(in, line);) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (!line.empty() && line.find_first_of("/\\") == std::string::npos) names.push_back(line);
  }
  return names;
}

// FrameLabel tags (43, long length 4: "INT\0" ... "ESN\0") swapped INT <-> ESN.
bool SwapLanguageFrames(std::vector<uint8_t>& body) {
  static constexpr uint8_t kLabel[] = {0xFF, 0x0A, 0x04, 0x00, 0x00, 0x00};
  std::vector<size_t> found[2];
  static constexpr char kLangs[2][4] = {"INT", "ESN"};
  for (size_t at = 0; at + sizeof(kLabel) + 4 <= body.size(); ++at) {
    if (std::memcmp(&body[at], kLabel, sizeof(kLabel)) != 0) continue;
    for (int l = 0; l < 2; ++l) {
      if (std::memcmp(&body[at + sizeof(kLabel)], kLangs[l], 4) == 0) {
        found[l].push_back(at + sizeof(kLabel));
      }
    }
  }
  if (found[0].empty() || found[0].size() != found[1].size()) return false;
  for (int l = 0; l < 2; ++l) {
    for (size_t at : found[l]) std::memcpy(&body[at], kLangs[1 - l], 3);
  }
  return true;
}

// `source` copied to `folder` with its language frames swapped, unless the
// copy there is already of this `source` (its size and time, in
// `folder`/stamps). Returns whether the copy is there.
bool BuildEnglishFrames(const fs::path& source, const fs::path& folder) {
  std::error_code ec;
  const auto size = fs::file_size(source, ec);
  if (ec) return false;
  const auto time = fs::last_write_time(source, ec).time_since_epoch().count();
  const std::string name = rex::path_to_utf8(source.filename());
  const std::string stamp = std::to_string(size) + " " + std::to_string(static_cast<long long>(time));
  const fs::path stamp_path = folder / "stamps" / (name + ".txt");
  {
    std::ifstream in(stamp_path, std::ios::binary);
    std::stringstream old;
    old << in.rdbuf();
    if (old.str() == stamp && fs::exists(folder / name, ec)) return true;
  }
  std::vector<uint8_t> body;
  std::string error;
  if (!UnpackPackage(source, body, &error)) {
    REXLOG_WARN("Translation: {}", error);
    return false;
  }
  if (!SwapLanguageFrames(body)) {
    REXLOG_WARN("Translation: no language frames in {}", source.string());
    return false;
  }
  fs::create_directories(folder / "stamps", ec);
  if (!WriteFileAtomic(folder / name, body)) {
    REXLOG_WARN("Translation: can't write to {}", folder.string());
    return false;
  }
  std::ofstream(stamp_path, std::ios::binary) << stamp;
  REXLOG_INFO("Translation: {} built with English pictures", name);
  return true;
}

fs::path EnglishFramesFolder() {
  const fs::path cache = asura::ui::GameCacheRoot();
  return cache.empty() ? fs::path() : cache / "translation_frames";
}

}  // namespace

void ApplyTranslation(rex::Runtime* runtime, uint32_t language) {
  namespace fs = std::filesystem;
  if (!runtime || !asura::ui::IsTranslation(language)) return;
  const fs::path dir = asura::ui::TranslationDir(language);
  if (dir.empty()) {
    REXLOG_WARN("Translation: no assets/translations folder next to the executable; the game "
                "stays in its own language");
    return;
  }
  // The folders the translation has files in, each mounted as a device.
  struct Folder {
    const char* device;
    const char* game_folder;  // relative to d:
    const char* host;         // relative to the translation's folder
  };
  static constexpr Folder kFolders[] = {
      {"\\Device\\AsuraTranslationCooked", "BCGame\\CookedXbox360", "BCGame/CookedXbox360"},
      {"\\Device\\AsuraTranslationMovies", "BCGame\\Movies", "BCGame/Movies"},
  };
  size_t replaced = 0;
  for (const Folder& folder : kFolders) {
    const fs::path host = dir / folder.host;
    std::error_code ec;
    if (!fs::is_directory(host, ec)) continue;
    std::vector<std::string> names;
    for (const auto& entry : fs::directory_iterator(host, ec)) {
      if (entry.is_regular_file(ec)) names.push_back(entry.path().filename().string());
    }
    replaced += ReplaceGameFiles(runtime, folder.device, host, folder.game_folder, names);
  }
  REXLOG_INFO("Translation: {} game files from {}", replaced, dir.string());

  const std::vector<std::string> frames = EnglishFramePackages(dir);
  const fs::path frames_folder = EnglishFramesFolder();
  if (!frames.empty() && !frames_folder.empty()) {
    const fs::path cooked = runtime->game_data_root() / "BCGame" / "CookedXbox360";
    const fs::path folder = frames_folder / "BCGame";
    std::vector<std::string> built;
    std::error_code ec;
    for (const std::string& name : frames) {
      if (fs::exists(cooked / name, ec) && BuildEnglishFrames(cooked / name, folder)) {
        built.push_back(name);
      }
    }
    if (!built.empty()) {
      ReplaceGameFiles(runtime, "\\Device\\AsuraTranslationFrames", folder, "BCGame\\CookedXbox360",
                       built);
    }
  }

  // Downloadable content: the packages bring their own text (<name>.esn
  // next to their packages), which wins over the game's. The translation's
  // DLC/<folder>/... files go in place of those in each package's folder
  // (<package>/<folder>/...) when the game mounts it; so do the
  // english_frames.txt packages it has (<package>/<folder>/CookedXbox360).
  const fs::path dlc = dir / "DLC";
  std::error_code ec;
  if (!fs::is_directory(dlc, ec) && frames.empty()) return;
  rex::system::xam::SetContentMountedCallback(
      [runtime, dlc, frames, frames_folder](const std::string& device_path,
                                            const fs::path& package_path,
                                            const rex::system::xam::XCONTENT_AGGREGATE_DATA&) {
        std::error_code ec;
        size_t count = 0;
        std::string vfs_root = device_path;
        if (!vfs_root.empty() && vfs_root.back() == '\\') vfs_root.pop_back();
        if (!frames.empty() && !frames_folder.empty()) {
          for (const auto& top : fs::directory_iterator(package_path, ec)) {
            const fs::path cooked = top.path() / "CookedXbox360";
            if (!fs::is_directory(cooked, ec)) continue;
            const std::string folder_name = rex::path_to_utf8(top.path().filename());
            const fs::path folder = frames_folder / "DLC" / folder_name;
            bool any = false;
            for (const std::string& name : frames) {
              if (fs::exists(cooked / name, ec)) any |= BuildEnglishFrames(cooked / name, folder);
            }
            // The copies only (their stamps are in a folder of their own).
            if (any) {
              count += ReplaceFilesInFolder(runtime, vfs_root + "\\" + folder_name + "\\CookedXbox360",
                                            folder);
            }
          }
        }
        if (!fs::is_directory(dlc, ec)) {
          if (count) {
            REXLOG_INFO("Translation: {} files in {}", count, package_path.filename().string());
          }
          return;
        }
        for (const auto& top : fs::directory_iterator(dlc, ec)) {
          if (!top.is_directory(ec) || !fs::is_directory(package_path / top.path().filename(), ec))
            continue;
          // Every folder under DLC/<folder> that has files, at the same place in the package.
          for (auto it = fs::recursive_directory_iterator(top.path(), ec);
               it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            std::string vfs = vfs_root;
            for (const auto& part : fs::relative(it->path(), dlc, ec)) {
              vfs += "\\" + rex::path_to_utf8(part);
            }
            count += ReplaceFilesInFolder(runtime, vfs, it->path());
          }
        }
        if (count) {
          REXLOG_INFO("Translation: {} files in {}", count, package_path.filename().string());
        }
      });
}

}  // namespace asura::game
