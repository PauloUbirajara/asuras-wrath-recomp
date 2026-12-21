#include "controller_mappings.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>
#include <string_view>
#include <vector>

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_system.h>
#include <SDL3/SDL_timer.h>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "../platform/platform.h"
#include "../ui/launcher_text.h"

namespace asura::input {
namespace {

std::mutex g_mutex;
std::filesystem::path g_file;

std::vector<std::string> ReadLines() {
  std::vector<std::string> lines;
  std::ifstream in(g_file);
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) lines.push_back(line);
  }
  return lines;
}

bool WriteLines(const std::vector<std::string>& lines) {
  std::error_code ec;
  std::filesystem::create_directories(g_file.parent_path(), ec);
  const auto temp = std::filesystem::path(g_file).concat(".tmp");
  {
    std::ofstream out(temp, std::ios::trunc);
    out << "# Controller mappings from Controls > Setup (SDL gamecontrollerdb format)\n";
    for (const auto& line : lines) {
      if (line.rfind('#', 0) != 0) out << line << '\n';
    }
    if (!out) return false;
  }
  std::filesystem::rename(temp, g_file, ec);
  return !ec;
}

bool IsModel(const std::string& line, const std::string& guid) {
  return line.size() > guid.size() && line.compare(0, guid.size(), guid) == 0 &&
         line[guid.size()] == ',';
}

// A path as UTF-8, which SDL expects. path::string() is the ANSI code page
// on Windows and throws for a folder name it can't hold (e.g. Cyrillic or
// Japanese on a Western Windows).
std::string Utf8(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

// The player's Setup lines as SDL's mappings hint, which SDL reads each time
// its gamepad subsystem starts: kept as the file is, or a restart (leaving
// Controls > Setup) brings back the setup as it was at launch. g_mutex held.
void SetHintFromFile() {
  std::string own;
  for (const auto& line : ReadLines()) {
    if (line.rfind('#', 0) != 0) own += line + '\n';
  }
  SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG, own.empty() ? nullptr : own.c_str());
}

}  // namespace

// SDL loads, when its gamepad subsystem starts, the mappings file (the
// community database in assets/controllers) and then the mappings hint (the
// player's Setup lines), so those win for the same controller. Nothing is
// written: the database is read where it ships.
void SetControllerMappingsFile(const std::filesystem::path& file) {
  std::lock_guard lock(g_mutex);
  g_file = file;
  const auto db = platform::ExePath().parent_path() / "assets" / "controllers" /
                  "gamecontrollerdb.txt";
  std::error_code ec;
  // Left by 0.4.6, which merged both into this file.
  std::filesystem::remove(file.parent_path() / ".controller_mappings_merged.txt", ec);
  if (std::filesystem::is_regular_file(db, ec)) {
    SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE, Utf8(db).c_str());
  }
  SetHintFromFile();
  // The SDK's own file (default "gamecontrollerdb.txt", relative to the working
  // directory) would load after these and replace the player's mappings.
  if (rex::cvar::GetFlagSource("hid_mappings_file") == rex::cvar::Source::kDefault) {
    rex::cvar::SetFlagByName("hid_mappings_file", "");
  }
}

std::string SavedControllerMapping(const std::string& guid) {
  std::lock_guard lock(g_mutex);
  if (g_file.empty()) return {};
  for (const auto& line : ReadLines()) {
    if (IsModel(line, guid)) return line;
  }
  return {};
}

bool SaveControllerMapping(const std::string& guid, const std::string& mapping) {
  {
    std::lock_guard lock(g_mutex);
    if (g_file.empty()) return false;
    std::vector<std::string> lines;
    for (auto& line : ReadLines()) {
      if (!IsModel(line, guid)) lines.push_back(std::move(line));
    }
    lines.push_back(mapping);
    if (!WriteLines(lines)) {
      REXLOG_WARN("Controller setup: cannot write {}", Utf8(g_file));
      return false;
    }
    SetHintFromFile();
  }
  if (SDL_AddGamepadMapping(mapping.c_str()) < 0) {
    REXLOG_WARN("Controller setup: SDL refused the mapping {}: {}", mapping, SDL_GetError());
  }
  REXLOG_INFO("Controller setup: saved {}", mapping);
  return true;
}

bool RemoveControllerMapping(const std::string& guid) {
  std::lock_guard lock(g_mutex);
  if (g_file.empty()) return false;
  std::vector<std::string> lines;
  for (auto& line : ReadLines()) {
    if (!IsModel(line, guid)) lines.push_back(std::move(line));
  }
  if (!WriteLines(lines)) return false;
  SetHintFromFile();
  return true;
}

namespace {

std::filesystem::path g_android_file;
bool g_android_watch = false;

std::string Trimmed(std::string text) {
  std::replace(text.begin(), text.end(), ',', ' ');
  const size_t first = text.find_first_not_of(' ');
  const size_t last = text.find_last_not_of(' ');
  return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}

// A pad SDL doesn't know gets a layout guessed from Android's key codes (SDL
// names that mapping "*"). Cheap pads share USB ids and often send the wrong
// codes, so their buttons come out swapped: point the player to the setup.
void HintGuessedLayout(SDL_JoystickID id, const std::string& name) {
  char* mapping = SDL_GetGamepadMappingForID(id);
  if (!mapping) return;
  const std::string_view text = mapping;
  const size_t comma = text.find(',');
  const bool guessed = comma != std::string_view::npos && text.substr(comma + 1, 2) == "*,";
  SDL_free(mapping);
  if (!guessed) return;
  {
    // Once per connection, not on every resume; the watch runs on Android's UI thread.
    static std::mutex mutex;
    static std::set<SDL_JoystickID> hinted;
    std::lock_guard lock(mutex);
    if (!hinted.insert(id).second) return;
  }
  REXLOG_INFO("Controller setup: {} has no known layout, so its buttons are guessed", name);
#ifdef __ANDROID__
  const std::string message = std::string(name.empty() ? asura::ui::T("Controller") : name) + ": " +
                              asura::ui::T("buttons wrong? Map them in Controls > Controller setup.");
  SDL_ShowAndroidToast(message.c_str(), 1, -1, 0, 0);
#endif
}

// The setup line for this controller: by vendor and product, else (no
// USB ids) by name. None: a hint if SDL only guessed its layout.
void ApplyAndroidSetupTo(SDL_JoystickID id) {
  const int vendor = SDL_GetJoystickVendorForID(id);
  const int product = SDL_GetJoystickProductForID(id);
  const char* sdl_name = SDL_GetJoystickNameForID(id);
  const std::string name = Trimmed(sdl_name ? sdl_name : "");
  std::ifstream in(g_android_file);
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    const size_t c1 = line.find(','), c2 = line.find(',', c1 + 1), c3 = line.find(',', c2 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos || c3 == std::string::npos) continue;
    const int v = std::atoi(line.substr(0, c1).c_str());
    const int p = std::atoi(line.substr(c1 + 1, c2 - c1 - 1).c_str());
    const std::string n = Trimmed(line.substr(c2 + 1, c3 - c2 - 1));
    const bool match = (v || p) ? v == vendor && p == product : n == name;
    if (!match) continue;
    char guid[64] = {};
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    const std::string mapping = std::string(guid) + "," + (n.empty() ? "Controller" : n) + "," +
                                line.substr(c3 + 1);
    if (SDL_AddGamepadMapping(mapping.c_str()) < 0) {
      REXLOG_WARN("Controller setup: SDL refused {}: {}", mapping, SDL_GetError());
    } else {
      REXLOG_INFO("Controller setup: {} uses {}", name, mapping);
    }
    return;
  }
  HintGuessedLayout(id, name);
}

bool SDLCALL AndroidSetupWatch(void*, SDL_Event* e) {
  if (e->type == SDL_EVENT_JOYSTICK_ADDED) {
    const char* name = SDL_GetJoystickNameForID(e->jdevice.which);
    REXLOG_INFO("Controllers: SDL added \"{}\"", name ? name : "?");
    ApplyAndroidSetupTo(e->jdevice.which);
  }
  return true;
}

// SDL on Android finds controllers only while events are pumped (it asks
// Java for the input devices every 3 s, from the pump). With poll sentinels
// off (src/ui/window_icon.cpp) the UI thread's SDL_WaitEvent really sleeps
// until an event comes, so a controller connected after the start, or one
// Android reported late, was never found. An empty event each second wakes
// the wait for one pump.
Uint32 SDLCALL WakeForControllers(void*, SDL_TimerID, Uint32 interval) {
  // Once, 10 s in: what SDL has by then, for the log.
  static int ticks = 0;
  if (++ticks == 10) {
    int count = 0;
    std::string names;
    if (SDL_JoystickID* ids = SDL_GetJoysticks(&count)) {
      for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        names += fmt::format("{}\"{}\" {:04x}:{:04x}{}", i ? "; " : "", name ? name : "?",
                             SDL_GetJoystickVendorForID(ids[i]), SDL_GetJoystickProductForID(ids[i]),
                             SDL_IsGamepad(ids[i]) ? " gamepad" : "");
      }
      SDL_free(ids);
    }
    REXLOG_INFO("Controllers: SDL has {} joystick(s) after 10 s: {}", count, names);
  }
  static const Uint32 type = SDL_RegisterEvents(1);
  if (type) {
    SDL_Event e{};
    e.type = type;
    SDL_PushEvent(&e);
  }
  return interval;
}

}  // namespace

void ApplyAndroidControllerSetup(const std::filesystem::path& file) {
  g_android_file = file;
  if (!g_android_watch) {
    g_android_watch = SDL_AddEventWatch(&AndroidSetupWatch, nullptr);
    SDL_AddTimer(1000, &WakeForControllers, nullptr);
    const char* devices = std::getenv("ASURA_ANDROID_INPUT_DEVICES");
    REXLOG_INFO("Controllers: Android input devices: {}", devices && *devices ? devices : "(none)");
  }
  int count = 0;
  if (SDL_JoystickID* ids = SDL_GetJoysticks(&count)) {
    for (int i = 0; i < count; ++i) ApplyAndroidSetupTo(ids[i]);
    SDL_free(ids);
  }
}

}  // namespace asura::input
