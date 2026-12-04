#include "ui/beside_launcher.h"

#include <system_error>

namespace asura::ui {
namespace fs = std::filesystem;

namespace {
bool g_fresh_install = false;
}

void SetFreshInstall(bool fresh) { g_fresh_install = fresh; }
bool FreshInstall() { return g_fresh_install; }

bool HasSaveData(const fs::path& files) {
  std::error_code ec;
  if (files.empty() || !fs::is_directory(files, ec)) return false;
  for (const auto& profile : fs::directory_iterator(files, ec)) {
    if (fs::exists(profile.path() / "43430817" / "00000001" / "SAVEDATA.DAT", ec)) return true;
  }
  return false;
}

namespace {

// Folders that are never the player's: big trees the game makes itself.
bool Skip(const fs::path& dir) {
  const std::string name = dir.filename().string();
  return name.empty() || name[0] == '.' || name == "cache" || name == "logs" ||
         name == "traces" || name == "0000000000000000" || name == "43430817";
}

void Walk(const fs::path& dir, int depth, size_t& budget, BesideLauncher& found) {
  std::error_code ec;
  if (found.game.empty() && fs::is_regular_file(dir / "default.xex", ec)) found.game = dir;
  if (found.files.empty() && HasSaveData(dir)) found.files = dir;
  if (depth == 0 || (!found.game.empty() && !found.files.empty())) return;
  for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
    if (budget == 0) return;  // a huge folder (Downloads, a drive): stop looking
    --budget;
    std::error_code type_ec;
    if (!entry.is_directory(type_ec) || entry.is_symlink(type_ec) || Skip(entry.path())) continue;
    Walk(entry.path(), depth - 1, budget, found);
  }
}

}  // namespace

BesideLauncher ScanBesideLauncher(const fs::path& dir, int depth) {
  BesideLauncher found;
  size_t budget = 5000;
  std::error_code ec;
  if (!dir.empty() && fs::is_directory(dir, ec)) Walk(dir, depth, budget, found);
  return found;
}

}  // namespace asura::ui
