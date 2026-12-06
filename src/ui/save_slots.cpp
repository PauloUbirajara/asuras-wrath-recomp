#include "ui/save_slots.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <string>
#include <system_error>

#include "platform/platform.h"
#include "ui/launcher_text.h"
#include "ui/save_data.h"

namespace asura::ui {
namespace fs = std::filesystem;

namespace {

constexpr const char* kProfile = "B13EBABEBABEBABE";
constexpr const char* kTitle = "43430817";
constexpr const char* kSaveName = "SAVEDATA.DAT";
constexpr const char* kSlots = "save_slots";
constexpr const char* kFirst = "first";  // the id the save before any slot gets

bool IsSaveName(const fs::path& path) {
  std::string name = path.filename().string();
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::toupper(c); });
  return name == kSaveName;
}

bool IsSave(const fs::path& file) {
  SaveSummary summary;
  return ReadSaveSummary(file, &summary);
}

std::string ReadAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool WriteAll(const fs::path& path, const std::string& text) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  return bool(out);
}

std::string Now(const char* format) {
  const std::tm tm = platform::LocalTime(std::time(nullptr));
  char text[32];
  std::strftime(text, sizeof(text), format, &tm);
  return text;
}

fs::path AchievementsIn(const fs::path& root) {
  return ProfileFolder(root) / "achievements" / (std::string(kTitle) + ".toml");
}

std::string ActiveId(const fs::path& files) {
  std::string id = ReadAll(files / kSlots / "active");
  while (!id.empty() && std::isspace(static_cast<unsigned char>(id.back()))) id.pop_back();
  return id;
}

// The first slot: the save that was there (the profile's folder as it is,
// and the SDK's shared achievements moved in, as the game does at start, so
// they stay with it).
std::string EnsureSlots(const fs::path& files) {
  std::error_code ec;
  if (!ActiveId(files).empty()) return {};
  const fs::path shared = files / "achievements" / (std::string(kTitle) + ".toml");
  const fs::path own = AchievementsIn(files);
  if (!fs::exists(own, ec) && fs::is_regular_file(shared, ec)) {
    fs::create_directories(own.parent_path(), ec);
    fs::rename(shared, own, ec);
  }
  if (!WriteAll(files / kSlots / kFirst / "slot.txt", "added=\n") ||
      !WriteAll(files / kSlots / "active", kFirst)) {
    return T("Could not write ") + (files / kSlots).string();
  }
  return {};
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
    } else if (depth > 0 && entry.is_directory(type_ec) && !entry.is_symlink(type_ec)) {
      // Not the folders the game makes for itself.
      const std::string name = entry.path().filename().string();
      if (name.empty() || name[0] == '.' || name == "cache" || name == "logs" || name == "traces" ||
          name == "0000000000000000") {
        continue;
      }
      Walk(entry.path(), depth - 1, budget, best, best_time);
    }
  }
}

}  // namespace

fs::path ProfileFolder(const fs::path& root) { return root / kProfile; }

fs::path SaveFileIn(const fs::path& root) {
  return ProfileFolder(root) / kTitle / "00000001" / kSaveName / kSaveName;
}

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

std::vector<SaveSlot> ListSaveSlots(const fs::path& files) {
  std::vector<SaveSlot> slots;
  std::error_code ec;
  const std::string active = ActiveId(files);
  if (active.empty()) {
    // No slot yet: the profile's save, if any.
    if (fs::exists(SaveFileIn(files), ec)) {
      // Its achievements may still be in the SDK's shared file (moved at start).
      fs::path toml = AchievementsIn(files);
      if (!fs::exists(toml, ec)) toml = files / "achievements" / (std::string(kTitle) + ".toml");
      slots.push_back({"", "", "", true, 1, SaveFileIn(files), toml});
    }
    return slots;
  }
  for (const auto& entry : fs::directory_iterator(files / kSlots, ec)) {
    if (!entry.is_directory(ec)) continue;
    SaveSlot slot;
    slot.id = entry.path().filename().string();
    slot.active = slot.id == active;
    const fs::path root = slot.active ? files : entry.path();
    slot.save = SaveFileIn(root);
    slot.achievements = AchievementsIn(root);
    std::ifstream in(entry.path() / "slot.txt");
    for (std::string line; std::getline(in, line);) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.rfind("source=", 0) == 0) slot.source = line.substr(7);
      if (line.rfind("added=", 0) == 0) slot.added = line.substr(6);
    }
    slots.push_back(std::move(slot));
  }
  // Numbered in the order added (the first one has no date), shown in use first.
  std::sort(slots.begin(), slots.end(), [](const SaveSlot& a, const SaveSlot& b) {
    return a.added != b.added ? a.added < b.added : a.id < b.id;
  });
  for (size_t i = 0; i < slots.size(); ++i) slots[i].number = int(i) + 1;
  std::stable_sort(slots.begin(), slots.end(), [](const SaveSlot& a, const SaveSlot& b) {
    if (a.active != b.active) return a.active;
    return a.added > b.added;
  });
  return slots;
}

std::string UseSaveSlot(const fs::path& files, const std::string& id) {
  std::error_code ec;
  if (std::string error = EnsureSlots(files); !error.empty()) return error;
  const std::string active = ActiveId(files);
  if (id == active) return {};
  const fs::path slot = files / kSlots / id;
  if (id.empty() || !fs::is_directory(slot, ec)) return T("That save is gone: ") + id;
  // The one in use back to its slot, then this one in.
  const fs::path in_use = ProfileFolder(files);
  const fs::path parked = ProfileFolder(files / kSlots / active);
  if (fs::exists(in_use, ec)) {
    if (fs::exists(parked, ec)) return T("Could not switch: ") + parked.string() + " " + T("exists");
    fs::rename(in_use, parked, ec);
    if (ec) return T("Could not switch: ") + ec.message();
  }
  if (fs::exists(ProfileFolder(slot), ec)) {
    fs::rename(ProfileFolder(slot), in_use, ec);
    if (ec) {
      const std::string error = ec.message();
      fs::rename(parked, in_use, ec);  // back as it was
      return T("Could not switch: ") + error;
    }
  }
  if (!WriteAll(files / kSlots / "active", id)) return T("Could not write ") + (files / kSlots).string();
  return {};
}

std::string AddSaveSlot(const fs::path& file, const fs::path& source, const fs::path& files,
                        std::string* notice) {
  std::error_code ec;
  if (std::string error = EnsureSlots(files); !error.empty()) return error;
  // Already in the list: that one is put in use.
  const std::string bytes = ReadAll(file);
  for (const SaveSlot& slot : ListSaveSlots(files)) {
    if (fs::equivalent(slot.save, file, ec) || ReadAll(slot.save) == bytes) {
      if (notice) *notice = T("That save is already in the list: it is now the one in use.");
      return UseSaveSlot(files, slot.id);
    }
  }
  std::string id = Now("%Y%m%d-%H%M%S");
  for (int i = 2; fs::exists(files / kSlots / id, ec); ++i) id = Now("%Y%m%d-%H%M%S") + "-" + std::to_string(i);
  const fs::path slot = files / kSlots / id;
  // The header (the save's name on the dashboard) isn't taken: one from
  // another profile would point the game elsewhere, and the game makes its
  // own when it saves.
  fs::create_directories(SaveFileIn(slot).parent_path(), ec);
  fs::copy_file(file, SaveFileIn(slot), fs::copy_options::overwrite_existing, ec);
  if (ec) {
    const std::string error = ec.message();
    fs::remove_all(slot, ec);
    return T("Could not copy the save: ") + error;
  }
  // Its achievements: <root>/<profile>/43430817/00000001/SAVEDATA.DAT/SAVEDATA.DAT
  // has them at <root>/<profile>/achievements/ (or, older, <root>/achievements/).
  const fs::path profile = file.parent_path().parent_path().parent_path().parent_path();
  for (const fs::path& toml : {profile / "achievements" / (std::string(kTitle) + ".toml"),
                               profile.parent_path() / "achievements" / (std::string(kTitle) + ".toml")}) {
    if (fs::is_regular_file(toml, ec)) {
      fs::create_directories(AchievementsIn(slot).parent_path(), ec);
      fs::copy_file(toml, AchievementsIn(slot), fs::copy_options::overwrite_existing, ec);
      break;
    }
  }
  WriteAll(slot / "slot.txt", "source=" + source.string() + "\nadded=" + Now("%Y-%m-%d %H:%M:%S") + "\n");
  return UseSaveSlot(files, id);
}

std::string DeleteSaveSlot(const fs::path& files, const std::string& id) {
  std::error_code ec;
  if (id.empty() || id == ActiveId(files)) return T("The save in use can't be deleted here.");
  fs::remove_all(files / kSlots / id, ec);
  return ec ? T("Could not delete the save.") : std::string();
}

int CountUnlocked(const fs::path& toml) {
  std::ifstream in(toml);
  int count = 0;
  for (std::string line; std::getline(in, line);) count += line.rfind("[unlocked.", 0) == 0;
  return count;
}

}  // namespace asura::ui
