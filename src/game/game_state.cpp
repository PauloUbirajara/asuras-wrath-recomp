#include "game_state.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <rex/filesystem.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/runtime.h>

#include "game_files.h"

namespace asura::game {
namespace {

using rex::filesystem::Entry;
using Clock = std::chrono::steady_clock;

std::mutex g_mutex;
GameState g_state;  // under g_mutex (options / paused: from the times below)
std::atomic<int64_t> g_options_seen{0}, g_pause_seen{0};  // Clock ticks, 0 = never

int64_t Now() { return Clock::now().time_since_epoch().count(); }
bool Recent(const std::atomic<int64_t>& seen) {
  const int64_t at = seen.load(std::memory_order_relaxed);
  return at && Now() - at < std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)).count();
}

std::string Lower(std::string text) {
  for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// The stage of "bc-s010", "bc-s010_ste_bgs", "bc-endcredit_s010" (-1: none).
int StageOf(const std::string& name, size_t at) {
  if (name.size() < at + 4 || name[at] != 's') return -1;
  for (size_t i = 1; i <= 3; ++i) {
    if (!std::isdigit(static_cast<unsigned char>(name[at + i]))) return -1;
  }
  if (name.size() > at + 4 && name[at + 4] != '_' && name[at + 4] != '.') return -1;
  return std::atoi(name.substr(at + 1, 3).c_str());
}

void SetPlace(Place place, int stage, const std::string& why) {
  std::lock_guard lock(g_mutex);
  if (g_state.place == place && g_state.stage == stage) return;
  g_state.place = place;
  g_state.stage = stage;
  ++g_state.changes;
  REXLOG_INFO("Game state: {} (place {}, stage {})", why, int(place), stage);
}

// A map package opened (name in lowercase, without .xxx).
void MapOpened(const std::string& map) {
  Place place;
  int stage = -1;
  if (map == "bc-frontend" || map == "bc-menu" || map == "bc-savemenu") {
    place = Place::kMainMenu;
  } else if (map == "bc-chaptermenu") {
    place = Place::kEpisodeMenu;
  } else if (map.rfind("bc-collection", 0) == 0) {
    place = Place::kExtras;
  } else if (map == "bc-endcredit") {
    place = Place::kCredits;
  } else if (map.rfind("bc-endcredit_", 0) == 0 && (stage = StageOf(map, 13)) >= 0) {
    place = Place::kEpisode;  // each episode's own closing credits
  } else if ((stage = StageOf(map, 3)) >= 0 && map.rfind("bc-", 0) == 0) {
    place = Place::kEpisode;
  } else {
    return;  // loading screen, results: where the player was
  }
  SetPlace(place, stage, map);
}

// A map package's entry, standing in for the original: notes each open.
class WatchedEntry : public Entry {
 public:
  explicit WatchedEntry(std::unique_ptr<Entry> inner, std::string map)
      : Entry(inner->device(), inner->parent(), inner->path()),
        inner_(std::move(inner)),
        map_(std::move(map)) {
    name_ = inner_->name();
    attributes_ = inner_->attributes();
    size_ = inner_->size();
    allocation_size_ = inner_->allocation_size();
    create_timestamp_ = inner_->create_timestamp();
    access_timestamp_ = inner_->access_timestamp();
    write_timestamp_ = inner_->write_timestamp();
  }
  rex::X_STATUS Open(uint32_t desired_access, rex::filesystem::File** out_file) override {
    MapOpened(map_);
    return inner_->Open(desired_access, out_file);
  }
  bool can_map() const override { return inner_->can_map(); }
  std::unique_ptr<rex::memory::MappedMemory> OpenMapped(rex::memory::MappedMemory::Mode mode,
                                                        size_t offset, size_t length) override {
    MapOpened(map_);
    return inner_->OpenMapped(mode, offset, length);
  }

 private:
  std::unique_ptr<Entry> inner_;
  std::string map_;
};

// Entry::children_ is protected: reached through a derived class.
struct ChildrenOf : Entry {
  static std::vector<std::unique_ptr<Entry>>& Get(Entry* entry) {
    return entry->*(&ChildrenOf::children_);
  }
};

bool IsMap(const std::string& name) {
  if (name.size() < 7 || name.rfind("bc-", 0) != 0 || !name.ends_with(".xxx")) return false;
  const std::string stem = name.substr(0, name.size() - 4);
  return stem == "bc-frontend" || stem == "bc-menu" || stem == "bc-savemenu" ||
         stem == "bc-chaptermenu" || stem.rfind("bc-collection", 0) == 0 ||
         stem.rfind("bc-endcredit", 0) == 0 || StageOf(stem, 3) >= 0;
}

// Wraps the map packages in `folder` (once: entries already wrapped are skipped).
size_t WatchFolder(Entry* folder) {
  if (!folder) return 0;
  size_t watched = 0;
  for (auto& child : ChildrenOf::Get(folder)) {
    if (!child || (child->attributes() & rex::filesystem::kFileAttributeDirectory)) continue;
    if (dynamic_cast<WatchedEntry*>(child.get())) continue;
    const std::string name = Lower(child->name());
    if (!IsMap(name)) continue;
    child = std::make_unique<WatchedEntry>(std::move(child), name.substr(0, name.size() - 4));
    ++watched;
  }
  return watched;
}

}  // namespace

void WatchMapLoads(rex::Runtime* runtime) {
  auto* vfs = runtime ? runtime->file_system() : nullptr;
  if (!vfs) return;
  std::string root;
  if (!vfs->FindSymbolicLink("d:", root)) return;
  REXLOG_INFO("Game state: watching {} map packages",
              WatchFolder(vfs->ResolvePath(root + "\\BCGame\\CookedXbox360")));
  // Downloadable episodes (BC-S120, ...): in each package's <folder>\CookedXbox360,
  // mounted while the game runs.
  OnContentMounted([vfs](const std::string& device_path, const std::filesystem::path& package_path) {
    std::string top = device_path;
    if (!top.empty() && top.back() == '\\') top.pop_back();
    size_t watched = 0;
    std::error_code ec;
    for (const auto& sub : std::filesystem::directory_iterator(package_path, ec)) {
      if (!sub.is_directory(ec)) continue;
      const std::string folder = rex::path_to_utf8(sub.path().filename());
      watched += WatchFolder(vfs->ResolvePath(top + "\\" + folder + "\\CookedXbox360"));
    }
    if (watched) REXLOG_INFO("Game state: watching {} map packages in {}", watched, device_path);
  });
}

void NoteMovieDrawn(const std::string& name) {
  static std::mutex mutex;
  static std::set<std::string> seen;
  static std::map<std::string, int64_t> last_drawn;
  bool shown = false;  // drawn now, after not being drawn for a while
  {
    std::lock_guard lock(mutex);
    if (seen.insert(name).second) REXLOG_INFO("Game state: movie {}", name);
    if (name == "TitleMenu" || name == "ChapterMenu") {
      const int64_t now = Now(), before = last_drawn[name];
      shown = !before ||
              now - before > std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(2)).count();
      last_drawn[name] = now;
    }
  }
  // Back to the menus from an episode: the menu maps stay loaded (not opened
  // again), so their movies coming up tell it.
  if (shown) {
    SetPlace(name == "TitleMenu" ? Place::kMainMenu : Place::kEpisodeMenu, -1, "movie " + name);
  }
  if (name == "PauseMenu") g_pause_seen = Now();
  if (name.find("Option") != std::string::npos) g_options_seen = Now();
}

namespace {
std::atomic<int64_t> g_qte_seen{0};  // Clock ticks, 0 = never

bool SeenWithin(const std::atomic<int64_t>& seen, std::chrono::milliseconds ms) {
  const int64_t at = seen.load();
  return at && Now() - at < std::chrono::duration_cast<Clock::duration>(ms).count();
}
}  // namespace

void NoteQtePrompts(int count) {
  static std::atomic<int> last{0};
  if (last.exchange(count) != count) REXLOG_DEBUG("Game state: {} QTE prompts", count);
  if (count > 0) g_qte_seen = Now();
}

bool QtePromptShown() { return SeenWithin(g_qte_seen, std::chrono::milliseconds(250)); }


GameState CurrentGameState() {
  GameState state;
  {
    std::lock_guard lock(g_mutex);
    state = g_state;
  }
  state.options = Recent(g_options_seen);
  state.paused = Recent(g_pause_seen);
  return state;
}

}  // namespace asura::game
