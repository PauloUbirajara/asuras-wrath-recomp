#include "translation.h"

#include <filesystem>
#include <string>
#include <vector>

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/xam/content_manager.h>

#include "../ui/translation.h"
#include "game_files.h"

namespace asura::game {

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

  // Downloadable content: the packages bring their own text (<name>.esn
  // next to their packages), which wins over the game's. The translation's
  // DLC/<folder>/... files go in place of those in each package's folder
  // (<package>/<folder>/...) when the game mounts it.
  const fs::path dlc = dir / "DLC";
  std::error_code ec;
  if (!fs::is_directory(dlc, ec)) return;
  rex::system::xam::SetContentMountedCallback(
      [runtime, dlc](const std::string& device_path, const fs::path& package_path,
                     const rex::system::xam::XCONTENT_AGGREGATE_DATA&) {
        std::error_code ec;
        size_t count = 0;
        for (const auto& top : fs::directory_iterator(dlc, ec)) {
          if (!top.is_directory(ec) || !fs::is_directory(package_path / top.path().filename(), ec))
            continue;
          // Every folder under DLC/<folder> that has files, at the same place in the package.
          for (auto it = fs::recursive_directory_iterator(top.path(), ec);
               it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            std::string vfs = device_path;
            if (!vfs.empty() && vfs.back() == '\\') vfs.pop_back();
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
