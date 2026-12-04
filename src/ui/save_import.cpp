#include "ui/save_import.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <system_error>

#include "platform/platform.h"
#include "ui/launcher_text.h"
#include "ui/save_data.h"

namespace asura::ui {
namespace fs = std::filesystem;

namespace {

constexpr const char* kSaveName = "SAVEDATA.DAT";

bool IsSaveName(const fs::path& path) {
  std::string name = path.filename().string();
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::toupper(c); });
  return name == kSaveName;
}

bool IsSave(const fs::path& file) {
  SaveSummary summary;
  return ReadSaveSummary(file, &summary);
}

// Folders that never hold a save: the ones the game makes for itself.
bool Skip(const fs::path& dir) {
  const std::string name = dir.filename().string();
  return name.empty() || name[0] == '.' || name == "cache" || name == "logs" || name == "traces" ||
         name == "0000000000000000";
}

void Walk(const fs::path& dir, int depth, size_t& budget, fs::path& best,
          fs::file_time_type& best_time) {
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
    if (budget == 0) return;  // a huge folder (a drive, Downloads): stop looking
    --budget;
    std::error_code type_ec;
    if (entry.is_regular_file(type_ec)) {
      if (!IsSaveName(entry.path())) continue;
      const auto time = entry.last_write_time(type_ec);
      if ((best.empty() || time > best_time) && IsSave(entry.path())) {
        best = entry.path();
        best_time = time;
      }
    } else if (depth > 0 && entry.is_directory(type_ec) && !entry.is_symlink(type_ec) &&
               !Skip(entry.path())) {
      Walk(entry.path(), depth - 1, budget, best, best_time);
    }
  }
}

}  // namespace

fs::path FindSaveFile(const fs::path& where) {
  std::error_code ec;
  // A save is ~50 KB: a disc image or a package isn't read in.
  if (fs::is_regular_file(where, ec)) {
    return fs::file_size(where, ec) < (16u << 20) && !ec && IsSave(where) ? where : fs::path();
  }
  fs::path best;
  auto best_time = fs::file_time_type::min();
  size_t budget = 5000;
  // <Files>/<profile>/43430817/00000001/SAVEDATA.DAT/SAVEDATA.DAT: 5 levels.
  if (fs::is_directory(where, ec)) Walk(where, 5, budget, best, best_time);
  return best;
}

fs::path SaveFileIn(const fs::path& files) {
  return files / "B13EBABEBABEBABE" / "43430817" / "00000001" / kSaveName / kSaveName;
}

std::string ImportSave(const fs::path& from, const fs::path& files, fs::path* backup) {
  std::error_code ec;
  const fs::path to = SaveFileIn(files);
  if (fs::equivalent(from, to, ec)) return T("That is already the save in use.");
  const fs::path folder = to.parent_path();
  // The save there now: kept, never overwritten.
  if (fs::exists(folder, ec)) {
    const std::tm tm = platform::LocalTime(std::time(nullptr));
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H%M%S", &tm);
    fs::path keep = files / "save_backups" / stamp;
    for (int i = 2; fs::exists(keep, ec); ++i) {
      keep = files / "save_backups" / (std::string(stamp) + "_" + std::to_string(i));
    }
    fs::create_directories(keep, ec);
    fs::rename(folder, keep / kSaveName, ec);
    if (ec) return T("Could not move the current save aside: ") + ec.message();
    if (backup) *backup = keep;
  }
  // The header (its name for the dashboard) stays: it is this game's own,
  // and one from another profile would point the game elsewhere.
  fs::create_directories(folder, ec);
  const fs::path temp = fs::path(to).concat(".tmp");
  fs::copy_file(from, temp, fs::copy_options::overwrite_existing, ec);
  if (!ec) fs::rename(temp, to, ec);
  if (ec) {
    fs::remove(temp, ec);
    return T("Could not copy the save: ") + ec.message();
  }
  return {};
}

}  // namespace asura::ui
