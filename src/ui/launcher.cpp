#include "launcher.h"
#include "launcher_theme.h"
#include "beside_launcher.h"
#include "report_bundle.h"
#include "zip_reader.h"
#include "save_slots.h"

#include <cctype>
#include <cstdarg>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <unordered_set>
#include <utility>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/disc_image_device.h>
#include <rex/filesystem/devices/disc_image_entry.h>
#include <rex/filesystem/entry.h>
#include <rex/logging.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/vulkan/instance.h>
#include <rex/ui/window.h>

#include <SDL3/SDL.h>
#include <imgui_internal.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "../game/game_check.h"
#include "../game/frame_rate.h"
#include "fps_counter.h"
#include "../input/control_scheme.h"
#include "../input/key_event_pad.h"
#include "../input/keyboard_mouse.h"
#include "../input/pad_remap.h"
#include "../mantra_renderer/render_scale.h"
#include "../game/button_prompts.h"
#include "../game/camera.h"
#include "../game/scaleform_layout.h"
#include "../game/button_prompts.h"
#include "../game/cutscene_bars.h"
#include "../game/matinee_curves.h"
#include "../game/bink_native.h"
#include "../game/graphics_effects.h"
#include "../mantra_renderer/shader_cache_format.h"
#include "../platform/platform.h"
#include "about_info.h"
#include "game_assets.h"
#include "game_font.h"
#include "game_toast.h"
#include "notice_toast.h"
#include "launcher_nav.h"
#include "pad_style.h"
#include "launcher_text.h"
#include "translation.h"

extern "C" unsigned char* stbi_load_from_memory(const unsigned char* buffer, int len, int* x,
                                                 int* y, int* channels_in_file,
                                                 int desired_channels);
extern "C" void stbi_image_free(void* retval_from_stbi_load);

REXCVAR_DEFINE_BOOL(launcher, true, "Asura", "Show the launcher before the game starts");

namespace asura::ui {

namespace {

constexpr uint32_t kTitleId = 0x43430817;

// Greyed text that wraps at the panel's (or table cell's) edge instead of
// running past it: hints are long in some languages.
void HintText(const char* fmt, ...) IM_FMTARGS(1);
void HintText(const char* fmt, ...) {
  ImGui::PushTextWrapPos(0);
  va_list args;
  va_start(args, fmt);
  ImGui::TextDisabledV(fmt, args);
  va_end(args);
  ImGui::PopTextWrapPos();
}

// Keyboard bindings shown in Controls, in the game's button order.
// `control`: the pad control whose art the row shows (pad_remap.h
// PadControl; a stick's directions show the stick), -1 none.
struct BindRow {
  const char* label;
  const char* flag;
  int control = -1;
};
constexpr BindRow kBindRows[] = {
    {"A", "keybind_a", input::kPadA},
    {"B", "keybind_b", input::kPadB},
    {"X", "keybind_x", input::kPadX},
    {"Y", "keybind_y", input::kPadY},
    {"Left trigger", "keybind_left_trigger", input::kPadLT},
    {"Right trigger", "keybind_right_trigger", input::kPadRT},
    {"Left shoulder", "keybind_left_shoulder", input::kPadLB},
    {"Right shoulder", "keybind_right_shoulder", input::kPadRB},
    {"Left stick up", "keybind_lstick_up", ControllerSetup::kStickArt + 0},
    {"Left stick down", "keybind_lstick_down", ControllerSetup::kStickArt + 1},
    {"Left stick left", "keybind_lstick_left", ControllerSetup::kStickArt + 2},
    {"Left stick right", "keybind_lstick_right", ControllerSetup::kStickArt + 3},
    {"Left stick press", "keybind_lstick_press", input::kPadLS},
    {"Right stick up", "keybind_rstick_up", ControllerSetup::kStickArt + 4},
    {"Right stick down", "keybind_rstick_down", ControllerSetup::kStickArt + 5},
    {"Right stick left", "keybind_rstick_left", ControllerSetup::kStickArt + 6},
    {"Right stick right", "keybind_rstick_right", ControllerSetup::kStickArt + 7},
    {"Right stick press", "keybind_rstick_press", input::kPadRS},
    {"D-pad up", "keybind_dpad_up", input::kPadUp},
    {"D-pad down", "keybind_dpad_down", input::kPadDown},
    {"D-pad left", "keybind_dpad_left", input::kPadLeft},
    {"D-pad right", "keybind_dpad_right", input::kPadRight},
    {"Start", "keybind_start", input::kPadStart},
    {"Back", "keybind_back", input::kPadBack},
};

// The pc controls' rows of a section (input/control_scheme.h): kBindRows'
// controls, each with the section's flag.
const std::vector<BindRow>& PcBindRows(int section) {
  static const auto rows = [] {
    static std::array<std::vector<std::string>, input::kSectionCount> names;
    std::array<std::vector<BindRow>, input::kSectionCount> out;
    for (int s = 0; s < input::kSectionCount; ++s) {
      names[s].reserve(std::size(kBindRows));
      for (const BindRow& row : kBindRows) {
        names[s].push_back(input::PcFlag(input::Section(s), row.flag));
        out[s].push_back({row.label, names[s].back().c_str(), row.control});
      }
    }
    return out;
  }();
  return rows[std::clamp(section, 0, input::kSectionCount - 1)];
}

// The SDK's overlay keys (rex_app.cpp RegisterBind): one key each, no
// modifiers, active whether or not the keyboard plays.
constexpr BindRow kOverlayRows[] = {
    {"Achievements overlay", "bind_achievements"},
    {"Console", "bind_console"},
    {"Launcher (in game)", "bind_launcher"},
    {"Trace a frame", "bind_trace"},
};

bool IsOverlayBind(std::string_view flag) { return flag.rfind("bind_", 0) == 0; }

struct ScreenSize {
  int width, height;
};

// "1920 x 1080 (16:9)": the usual name of the shape, else the reduced ratio.
std::string SizeLabel(int width, int height) {
  struct Named {
    int w, h;
    const char* name;
  };
  static const Named kNames[] = {{4, 3, "4:3"},   {5, 4, "5:4"},     {3, 2, "3:2"},
                                 {16, 10, "16:10"}, {16, 9, "16:9"}, {64, 27, "21:9"},
                                 {43, 18, "21:9"}, {12, 5, "21:9"},  {32, 9, "32:9"}};
  std::string ratio;
  const double r = double(width) / double(std::max(height, 1));
  for (const auto& n : kNames) {
    if (std::abs(r - double(n.w) / n.h) < 0.012 * r) {
      ratio = n.name;
      break;
    }
  }
  if (ratio.empty()) {
    const int g = std::gcd(width, std::max(height, 1));
    ratio = std::to_string(width / g) + ":" + std::to_string(height / g);
  }
  return std::to_string(width) + " x " + std::to_string(height) + " (" + ratio + ")";
}

// The resolutions a monitor (1-based, 0 = primary) offers, largest first,
// plus the common small window sizes that fit on it.
std::vector<ScreenSize> MonitorSizes(int monitor) {
  int count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&count);
  const SDL_DisplayID display =
      monitor > 0 && monitor <= count ? displays[monitor - 1] : SDL_GetPrimaryDisplay();
  SDL_free(displays);
  std::vector<ScreenSize> sizes;
  int mode_count = 0;
  if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &mode_count)) {
    for (int i = 0; i < mode_count; ++i) sizes.push_back({modes[i]->w, modes[i]->h});
    SDL_free(modes);
  }
  int max_w = 0, max_h = 0;
  for (const auto& s : sizes) {
    max_w = std::max(max_w, s.width);
    max_h = std::max(max_h, s.height);
  }
  if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display)) {
    sizes.push_back({desktop->w, desktop->h});
    max_w = std::max(max_w, desktop->w);
    max_h = std::max(max_h, desktop->h);
  }
  static const ScreenSize kCommon[] = {{640, 480},   {800, 600},   {1024, 768},  {1280, 720},
                                       {1280, 800},  {1600, 900},  {1920, 1080}, {2560, 1080},
                                       {2560, 1440}, {3440, 1440}, {3840, 2160}};
  for (const auto& s : kCommon) {
    if (!max_w || (s.width <= max_w && s.height <= max_h)) sizes.push_back(s);
  }
  std::sort(sizes.begin(), sizes.end(), [](const ScreenSize& a, const ScreenSize& b) {
    return a.width != b.width ? a.width > b.width : a.height > b.height;
  });
  sizes.erase(std::unique(sizes.begin(), sizes.end(),
                          [](const ScreenSize& a, const ScreenSize& b) {
                            return a.width == b.width && a.height == b.height;
                          }),
              sizes.end());
  return sizes;
}

const char* AspectName(AspectMode mode) {
  switch (mode) {
    case AspectMode::kFill: return "fill";
    case AspectMode::kStretch: return "stretch";
    case AspectMode::kWidescreen: return "widescreen";
    default: return "fit";
  }
}

// Whether something other than the defaults (command line, environment,
// config TOML) set the flag; the launcher leaves those alone.
bool SetElsewhere(std::string_view name) {
  const auto source = rex::cvar::GetFlagSource(name);
  return source != rex::cvar::Source::kDefault && source != rex::cvar::Source::kRuntime;
}

// Sets a flag nothing else set, keeping it a default (so the config TOML is
// not written with it and a later command line still wins).
void SetIfUnset(std::string_view name, std::string_view value) {
  for (auto& entry : rex::cvar::GetRegistry()) {
    if (entry.name != name) continue;
    if (entry.source == rex::cvar::Source::kDefault && entry.setter) entry.setter(value);
    return;
  }
}

// Sets a flag through the registry (runs change callbacks, so the window
// follows), unless something else set it.
void SetLive(std::string_view name, std::string_view value) {
  if (SetElsewhere(name) || rex::cvar::GetFlagByName(name) == value) return;
  rex::cvar::SetFlagByName(name, value);
}

std::string FlagValue(std::string_view name) { return rex::cvar::GetFlagByName(name); }

std::string FlagDefault(std::string_view name) {
  const auto* info = rex::cvar::GetFlagInfo(name);
  return info ? info->default_value : std::string();
}

// The launcher's default key for a bind: the SDK's, except the performance
// overlay (its F3 traces a frame instead), the settings overlay (the
// launcher has the settings) and the console (a debugging tool; players
// opened it by accident), which have none. The console can still get a key
// in Controls › Keyboard.
// The keyboard's binds and mouse default to common PC game keys, by mode
// (input/keyboard_mouse.cpp DefaultKeys); the mouse mode is on by default.
std::string BindDefault(std::string_view name, bool mouse) {
  if (name == "bind_debug_overlay" || name == "bind_settings" || name == "bind_console") return {};
  if (name == "mnk_mouse") return "true";
  if (const char* keys = input::DefaultKeys(std::string(name).c_str(), mouse)) return keys;
  return FlagDefault(name);
}
std::string BindDefault(std::string_view name) {
  return BindDefault(name, FlagValue("mnk_mouse") == "true");
}
// Keyboard and mouse (launcher.cfg's mnk_mouse, on unless set off).
bool MouseMode(const LauncherSettings& s) {
  const auto it = s.binds.find("mnk_mouse");
  return it == s.binds.end() || it->second == "true";
}


std::vector<std::string> SplitKeys(const std::string& keys) {
  std::vector<std::string> out;
  std::stringstream in(keys);
  std::string token;
  while (std::getline(in, token, ',')) {
    const size_t a = token.find_first_not_of(' '), b = token.find_last_not_of(' ');
    out.push_back(a == std::string::npos ? std::string() : token.substr(a, b - a + 1));
  }
  return out;
}

std::string JoinKeys(const std::vector<std::string>& keys) {
  std::string out;
  for (const auto& k : keys) {
    if (k.empty()) continue;
    if (!out.empty()) out += ',';
    out += k;
  }
  return out;
}

bool IsModifierKey(rex::ui::VirtualKey vk) {
  using rex::ui::VirtualKey;
  switch (vk) {
    case VirtualKey::kShift:
    case VirtualKey::kControl:
    case VirtualKey::kMenu:
    case VirtualKey::kLShift:
    case VirtualKey::kRShift:
    case VirtualKey::kLControl:
    case VirtualKey::kRControl:
    case VirtualKey::kLMenu:
    case VirtualKey::kRMenu:
    case VirtualKey::kLWin:
    case VirtualKey::kRWin:
      return true;
    default:
      return false;
  }
}

std::string FormatBytes(uint64_t bytes) {
  char buffer[32];
  if (bytes >= (1ull << 30)) {
    std::snprintf(buffer, sizeof(buffer), "%.1f GB", double(bytes) / double(1ull << 30));
  } else if (bytes < (1ull << 20)) {
    std::snprintf(buffer, sizeof(buffer), "%.0f KB", std::ceil(double(bytes) / 1024.0));
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.0f MB", double(bytes) / double(1ull << 20));
  }
  return buffer;
}

bool IsDiscImage(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return false;
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
  return ext == ".iso" || ext == ".xiso";
}

bool IsShaderCacheFile(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return false;
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
  return ext == ".mshc";
}

}  // namespace

// --- Settings ----------------------------------------------------------------

std::filesystem::path LauncherSettings::PathIn(const std::filesystem::path& user_data_root) {
  return user_data_root / "launcher.cfg";
}

std::filesystem::path LauncherSettings::Locate(const std::filesystem::path& user_data_root) {
  namespace fs = std::filesystem;
  if (const char* env = std::getenv("ASURA_LAUNCHER_CONFIG"); env && *env) return env;
  const fs::path old = PathIn(user_data_root);
  const fs::path dir = platform::LauncherDir();
  if (dir.empty() || !platform::IsWritable(dir)) return old;
  const fs::path beside = PathIn(dir);
  std::error_code ec;
  if (beside != old && !fs::exists(beside, ec) && fs::exists(old, ec)) {
    fs::rename(old, beside, ec);
    if (ec) {
      // Another drive: copy, then remove the original.
      ec.clear();
      if (fs::copy_file(old, beside, ec)) fs::remove(old, ec);
    }
    if (ec) {
      REXLOG_WARN("launcher: couldn't move {} next to the launcher: {}", old.string(), ec.message());
      return old;
    }
    REXLOG_INFO("launcher: moved {} to {}", old.string(), beside.string());
  }
  return beside;
}

// hud_area= values: the HUD area's name and aspect (0 = the window's).
static constexpr struct {
  const char* name;
  double aspect;
} kHudAreas[] = {{"auto", 0.0},           {"4:3", 4.0 / 3.0},  {"16:9", 16.0 / 9.0},
                 {"16:10", 16.0 / 10.0}, {"21:9", 64.0 / 27.0}, {"32:9", 32.0 / 9.0}};

// upscaler= values, in mantra_set_upscaler's order.
static constexpr const char* kUpscalers[] = {"bilinear", "nearest", "sharp_bilinear", "bicubic",
                                             "fsr1",    "sgsr",    "nis"};

// movie_sides= values, in mantra_set_movie_sides's order.
static constexpr const char* kMovieSides[] = {"black", "fill", "stretch", "blur"};

bool LauncherSettings::Load(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) return false;
  std::string line;
  // Before render_scale: "Higher resolution" + a render height.
  bool native_render = false, have_scale = false, have_toast_position = false;
  int render_height = 720;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();  // a file edited on Windows
    const size_t eq = line.find('=');
    if (eq == std::string::npos || line[0] == '#') continue;
    const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
    const bool on = value == "1" || value == "true";
    if (key == "gpu") gpu = std::atoi(value.c_str());
    else if (key == "vsync") vsync = on;
    else if (key == "fullscreen") fullscreen = on;
    else if (key == "exclusive") exclusive = on;
    else if (key == "monitor") monitor = std::clamp(std::atoi(value.c_str()), 0, 16);
    else if (key == "keyboard") keyboard = on;
    else if (key == "screen_padding") screen_padding = std::clamp(std::atoi(value.c_str()), 0, 64);
    else if (key == "aspect")
      aspect = value == "fill"         ? AspectMode::kFill
               : value == "stretch"    ? AspectMode::kStretch
               : value == "widescreen" ? AspectMode::kWidescreen
                                       : AspectMode::kFit;
    else if (key == "upscaler") {
      for (int i = 0; i < int(std::size(kUpscalers)); ++i) {
        if (value == kUpscalers[i]) upscaler = i;
      }
      if (value == "lanczos") upscaler = 3;  // removed: bicubic is the nearest
    }
    else if (key == "sharpness") sharpness = std::clamp(std::atoi(value.c_str()), 0, 100);
    else if (key == "movie_sides") {
      for (int i = 0; i < int(std::size(kMovieSides)); ++i) {
        if (value == kMovieSides[i]) movie_sides = i;
      }
    }
    else if (key == "hud_area") {
      for (int i = 0; i < int(std::size(kHudAreas)); ++i) {
        if (value == kHudAreas[i].name) hud_area = i;
      }
    }
    else if (key == "fov") fov = std::clamp(std::atoi(value.c_str()), 50, 200);
    else if (key == "camera_shake") camera_shake = std::clamp(std::atoi(value.c_str()), 0, 100);
    else if (key == "window") std::sscanf(value.c_str(), "%dx%d", &window_width, &window_height);
    else if (key == "game_data") game_data = value;
    else if (key == "data_folder") data_folder = value;
    else if (key == "gpu_driver") gpu_driver = value;
    else if (key == "language") language = uint32_t(std::strtoul(value.c_str(), nullptr, 10));
    else if (key == "achievements_view") achievements_grid = value == "grid";
    else if (key == "deadzone_left") deadzone_left = std::strtod(value.c_str(), nullptr);
    else if (key == "deadzone_right") deadzone_right = std::strtod(value.c_str(), nullptr);
    else if (key == "vibration") vibration = std::clamp(std::atoi(value.c_str()), 0, 200);
    else if (key == "pad_backend") pad_backend = value == "sdl" ? 1 : value == "xinput" ? 2 : 0;
    else if (key == "button_prompts") button_prompts = value == "ps3" ? 1u : 0u;
    else if (key == "menu_button") menu_button = input::MenuButtonsFromName(value);
    else if (key == "trace_button") trace_button = input::MenuButtonsFromName(value);
    else if (key == "menu_back") menu_back_twice = value == "twice";
    else if (key == "show_fps") show_fps = on;
    else if (key == "fps_corner") fps_corner = std::clamp(std::atoi(value.c_str()), 0, 3);
    else if (key == "hide_cursor") hide_cursor = on;
    else if (key == "touch_menus") touch_menus = on;
    else if (key == "pad_cursor") pad_cursor = value;
    else if (key == "pad_cursor_speed") pad_cursor_speed = std::clamp(std::atoi(value.c_str()), 25, 300);
    else if (key == "pad_cursor_size") pad_cursor_size = std::clamp(std::atoi(value.c_str()), 50, 250);
    else if (key == "mute_background") mute_background = on;
    else if (key == "pause_background") pause_background = on;
    else if (key == "live_apply") live_apply = on;
    else if (key == "skip_intro") skip_intro = on;
    else if (key == "skip_launcher") skip_launcher = on;
    else if (key == "discord_status") discord_status = on;
    else if (key == "no_letterbox") no_letterbox = on;
    else if (key == "smooth_cutscenes") smooth_cutscenes = on;
    else if (key == "native_video") native_video = on;
    else if (key == "native_hud") native_hud = on;
    else if (key == "msaa") msaa = on;
    else if (key == "fxaa") fxaa = on;
    else if (key == "no_compression") no_compression = on;
    else if (key == "render_path") render_path = std::clamp(std::atoi(value.c_str()), 0, 2);
    else if (key == "dlc_shaders") dlc_shaders = on;
    // Dynamic shadows was an effect before Shadow quality had Off.
    else if (key == "fx_shadows") {
      if (!on) graphics.quality[game::kShadowQuality] = game::kQualityOff;
    }
    else if (key.rfind("fx_", 0) == 0) {
      for (size_t e = 0; e < game::kGraphicsEffectCount; ++e) {
        if (key.compare(3, std::string::npos, game::kGraphicsEffects[e].key) != 0) continue;
        uint32_t& off = graphics.effects_off;
        off = on ? off & ~(1u << e) : off | (1u << e);
      }
    }
    else if (key.rfind("quality_", 0) == 0) {
      for (size_t q = 0; q < game::kGraphicsQualityCount; ++q) {
        if (key.compare(8, std::string::npos, game::kGraphicsQualities[q].key) != 0) continue;
        const game::GraphicsQuality& quality = game::kGraphicsQualities[q];
        for (uint8_t l = quality.min_level; l <= quality.max_level; ++l) {
          if (value == game::kQualityNames[l]) graphics.quality[q] = l;
        }
      }
    }
    else if (key == "detailed_logs") detailed_logs = on;
    else if (key == "log_files") log_files = on;
    else if (key == "turbo") {
      turbo = 0;
      std::stringstream names(value);
      for (std::string name; std::getline(names, name, ',');) {
        const int control = input::PadControlFromName(name);
        if (control >= 0) turbo |= 1u << control;
      }
    }
    else if (key == "native_render") native_render = on;
    else if (key == "fps_cap") fps_cap = std::clamp(std::atoi(value.c_str()), 0, 999);
    else if (key == "render_height") render_height = std::clamp(std::atoi(value.c_str()), 360, 2880);
    else if (key == "render_scale") {
      render_scale = std::clamp(std::atoi(value.c_str()), 5, 400);  // any %: typed sizes
      have_scale = true;
    }
    else if (key == "render_size") {
      int w = 0, h = 0;
      if (std::sscanf(value.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
        render_px_w = std::clamp(w, 64, 5120);  // 5%..400% of 1280x720
        render_px_h = std::clamp(h, 36, 2880);
      } else {
        render_px_w = render_px_h = 0;
      }
    }
    else if (key == "render_scale_y") {
      const int pct = std::atoi(value.c_str());
      render_scale_y = pct > 0 ? std::clamp(pct, 5, 400) : 0;
    }
    else if (key == "integer_scaling") integer_scaling = on;
    else if (key == "theme") theme = LauncherThemeFor(value).Id();
    else if (key == "ui_zoom")
      ui_zoom = std::clamp((std::atoi(value.c_str()) + 5) / 10 * 10, 50, 200);
    else if (key == "texture_resolution")
      texture_resolution = value == "full" ? 1 : value == "half" ? 2 : value == "quarter" ? 3
                           : value == "eighth" ? 4 : 0;
    else if (key == "toasts") toasts = on;
    else if (key == "toast_position") {
      toast_position = std::clamp(std::atoi(value.c_str()), 0, 7);
      have_toast_position = true;
    } else if (key == "toast_corner" && !have_toast_position) {
      // Before the 8 positions: top left, top right, bottom left, bottom right.
      static constexpr int kCorner[] = {0, 2, 5, 7};
      toast_position = kCorner[std::clamp(std::atoi(value.c_str()), 0, 3)];
    } else if (key == "toast_size") {
      toast_size = std::clamp((std::atoi(value.c_str()) + 5) / 10 * 10, 50, 250);
    }
    else if (key == "toast_seconds")
      toast_seconds = std::clamp(std::strtod(value.c_str(), nullptr), 1.0, 15.0);
    else if (key == "trace_picture") trace_picture = on;
    else if (key == "trace_notice") trace_notice = on;
    else if (key == "trace_notice_position")
      trace_notice_position = std::clamp(std::atoi(value.c_str()), 0, 5);
    else if (key.rfind("pad.", 0) == 0) pad[key.substr(4)] = value;
    else if (key.rfind("flag.", 0) == 0) binds[key.substr(5)] = value;
    else if (key.rfind("env.", 0) == 0 && ValidEnvName(key.substr(4))) env[key.substr(4)] = value;
  }
  if (!have_scale && native_render) {
    render_scale = std::clamp((render_height * 100 / 720 + 2) / 5 * 5, 5, 400);
  }
  return true;
}

namespace {
std::filesystem::path BeforeImportFile(const std::filesystem::path& settings) {
  return std::filesystem::path(settings.string() + ".before-import");
}
std::filesystem::path ImportCheckFile(const std::filesystem::path& settings) {
  return std::filesystem::path(settings.string() + ".import-check");
}
}  // namespace

void KeepSettingsBeforeImport(const std::filesystem::path& settings) {
  namespace fs = std::filesystem;
  std::error_code ec;
  // An import over an import that hasn't been started with yet: the
  // settings from before the first are the ones to go back to.
  if (!fs::exists(ImportCheckFile(settings), ec)) {
    if (fs::is_regular_file(settings, ec)) {
      fs::copy_file(settings, BeforeImportFile(settings), fs::copy_options::overwrite_existing, ec);
    } else {
      fs::remove(BeforeImportFile(settings), ec);  // none before: going back removes it
    }
    if (ec) {
      REXLOG_WARN("launcher: cannot keep {}: {}", settings.string(), ec.message());
      return;
    }
  }
  std::ofstream(ImportCheckFile(settings), std::ios::trunc) << "1\n";
}

bool RestoreSettingsIfImportFailed(const std::filesystem::path& settings) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path check = ImportCheckFile(settings), before = BeforeImportFile(settings);
  if (!fs::exists(check, ec)) return false;
  if (fs::is_regular_file(before, ec)) {
    fs::rename(before, settings, ec);
    if (ec) fs::copy_file(before, settings, fs::copy_options::overwrite_existing, ec);
  } else {
    fs::remove(settings, ec);
  }
  fs::remove(before, ec);
  fs::remove(check, ec);
  REXLOG_WARN("launcher: the imported settings did not start; the previous ones are back ({})",
              settings.string());
  return true;
}

void StartedWithSettings(const std::filesystem::path& settings) {
  std::error_code ec;
  if (!std::filesystem::exists(ImportCheckFile(settings), ec)) return;
  std::filesystem::remove(ImportCheckFile(settings), ec);
  std::filesystem::remove(BeforeImportFile(settings), ec);
}

// launcher.cfg's texture_resolution= (and MANTRA_TEXTURE_RESOLUTION's) names.
const char* TextureResolutionName(int value) {
  static constexpr const char* kNames[] = {"auto", "full", "half", "quarter", "eighth"};
  return kNames[std::clamp(value, 0, 4)];
}

bool LauncherSettings::Save(const std::filesystem::path& path) const {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path);
  if (!out) return false;
  out << Serialize();
  return bool(out);
}

std::string LauncherSettings::Serialize() const {
  std::ostringstream out;
  out << "# Asura's Wrath Recompiled launcher settings\n"
      << "gpu=" << gpu << "\nvsync=" << vsync << "\nfullscreen=" << fullscreen << "\nexclusive=" << exclusive
      << "\nmonitor=" << monitor
      << "\nkeyboard=" << keyboard << "\naspect=" << AspectName(aspect)
      << "\nhud_area=" << kHudAreas[std::clamp(hud_area, 0, int(std::size(kHudAreas)) - 1)].name
      << "\nmovie_sides=" << kMovieSides[std::clamp(movie_sides, 0, int(std::size(kMovieSides)) - 1)]
      << "\nfov=" << fov
      << "\ncamera_shake=" << camera_shake << "\nscreen_padding=" << screen_padding << "\nwindow="
      << window_width << "x" << window_height << "\nlanguage=" << language
      << "\ngame_data=" << game_data << "\ndata_folder=" << data_folder << "\ngpu_driver=" << gpu_driver << "\ndeadzone_left=" << deadzone_left
      << "\ndeadzone_right=" << deadzone_right << "\nvibration=" << vibration
      << "\npad_backend=" << (pad_backend == 1 ? "sdl" : pad_backend == 2 ? "xinput" : "auto")
      << "\nbutton_prompts=" << (button_prompts == 1 ? "ps3" : "xbox360")
      << "\nmenu_button=" << input::MenuButtonsName(menu_button)
      << "\ntrace_button=" << input::MenuButtonsName(trace_button)
      << "\nmenu_back=" << (menu_back_twice ? "twice" : "once")
      << "\nshow_fps=" << show_fps << "\nfps_corner=" << fps_corner << "\nfps_cap=" << fps_cap << "\nrender_scale=" << render_scale
      << "\nrender_scale_y=" << render_scale_y
      << "\nrender_size=" << render_px_w << "x" << render_px_h
      << "\ninteger_scaling=" << integer_scaling
      << "\nupscaler=" << kUpscalers[std::clamp(upscaler, 0, int(std::size(kUpscalers)) - 1)]
      << "\nsharpness=" << sharpness
      << "\ntexture_resolution=" << TextureResolutionName(texture_resolution) << "\ntoasts=" << toasts << "\ntoast_position=" << toast_position << "\ntoast_size=" << toast_size
      << "\ntoast_seconds=" << toast_seconds << "\ntrace_picture=" << trace_picture
      << "\ntrace_notice=" << trace_notice << "\ntrace_notice_position=" << trace_notice_position
      << "\nui_zoom=" << ui_zoom << "\ntheme=" << theme
      << "\nhide_cursor=" << hide_cursor << "\ntouch_menus=" << touch_menus << "\npad_cursor=" << pad_cursor
      << "\npad_cursor_speed=" << pad_cursor_speed << "\npad_cursor_size=" << pad_cursor_size
      << "\nmute_background=" << mute_background << "\npause_background=" << pause_background
      << "\nlive_apply=" << live_apply
      << "\nskip_intro=" << skip_intro << "\nskip_launcher=" << skip_launcher
      << "\ndiscord_status=" << discord_status
      << "\nno_letterbox=" << no_letterbox << "\nsmooth_cutscenes=" << smooth_cutscenes
      << "\nnative_video=" << native_video
      << "\nnative_hud=" << native_hud << "\nmsaa=" << msaa << "\nfxaa=" << fxaa
      << "\nno_compression=" << no_compression << "\nrender_path=" << render_path
      << "\ndlc_shaders=" << dlc_shaders
      << "\ndetailed_logs=" << detailed_logs << "\nlog_files=" << log_files;
  for (size_t e = 0; e < game::kGraphicsEffectCount; ++e) {
    out << "\nfx_" << game::kGraphicsEffects[e].key << "=" << !(graphics.effects_off & (1u << e));
  }
  for (size_t q = 0; q < game::kGraphicsQualityCount; ++q) {
    out << "\nquality_" << game::kGraphicsQualities[q].key << "="
        << game::kQualityNames[graphics.quality[q]];
  }
  out << "\nturbo=";
  for (int c = 0, n = 0; c < input::kPadControlCount; ++c) {
    if (turbo & (1u << c)) out << (n++ ? "," : "") << input::PadControlName(c);
  }
  out
      << "\nachievements_view=" << (achievements_grid ? "grid" : "list") << "\n";
  for (const auto& [target, source] : pad) out << "pad." << target << "=" << source << "\n";
  for (const auto& [flag, value] : binds) out << "flag." << flag << "=" << value << "\n";
  for (const auto& [name, value] : env) out << "env." << name << "=" << value << "\n";
  return out.str();
}

// A function of the loaded mantra plugin (a shared library), or null when
// another renderer runs (or the game hasn't started it yet).
template <typename F>
static F MantraFunction(const char* symbol) {
  return reinterpret_cast<F>(platform::LoadedLibrarySymbol("rexgpu-mantra", symbol));
}

// Changes mantra's render scale (width and height) in the running game,
// through the loaded plugin (a shared library; nothing happens if another
// renderer runs).
static void RequestRenderScale(double factor_x, double factor_y) {
  using SetScale = void (*)(double, double);
  static SetScale set = nullptr;
  if (!set) set = MantraFunction<SetScale>(kMantraSetRenderScaleXy);

  if (set) {
    set(factor_x, factor_y);
  } else {
    REXLOG_WARN("launcher: mantra isn't loaded; the render scale applies on the next start");
  }
}

// Integer scaling in the running game, the same way (read from
// MANTRA_INTEGER_SCALING when mantra starts).
static void RequestIntegerScaling(bool on) {
  using SetInteger = void (*)(int);
  static SetInteger set = nullptr;
  if (!set) set = MantraFunction<SetInteger>(kMantraSetIntegerScaling);
  if (set) set(on ? 1 : 0);
}

// The upscaler in the running game, the same way (read from MANTRA_UPSCALER
// and MANTRA_SHARPNESS when mantra starts).
static void RequestFxaa(bool on) {
  using SetFxaa = void (*)(int);
  static SetFxaa set = nullptr;
  if (!set) set = MantraFunction<SetFxaa>(kMantraSetFxaa);
  if (set) set(on ? 1 : 0);
}

static void RequestUpscaler(int mode, int sharpness) {
  using SetUpscaler = void (*)(int, double);
  static SetUpscaler set = nullptr;
  if (!set) set = MantraFunction<SetUpscaler>(kMantraSetUpscaler);
  if (set) set(mode, sharpness / 100.0);
}

// Whether the running game's frame at `scale_x` x `scale_y` would be enlarged
// to the window (mantra_frame_enlarges_xy): -1 unknown (no game, or nothing
// presented yet).
static int FrameEnlarges(double scale_x, double scale_y) {
  using Enlarges = int (*)(double, double);
  static Enlarges get = nullptr;
  if (!get) get = MantraFunction<Enlarges>(kMantraFrameEnlargesXy);
  return get ? get(scale_x, scale_y) : -1;
}

// MANTRA_RENDER_SCALE set before the launcher's settings were first applied
// (from the shell): it wins over Render resolution.
bool RenderScaleFromEnvironment() {
  static const bool from_environment = std::getenv("MANTRA_RENDER_SCALE") != nullptr;
  return from_environment;
}

// Whether the shell set MANTRA_TEXTURE_RESOLUTION: checked once, before the
// launcher sets it from its own setting (ApplyLauncherDefaults).
bool TextureResolutionFromEnvironment() {
  static const bool from_environment = std::getenv("MANTRA_TEXTURE_RESOLUTION") != nullptr;
  return from_environment;
}

namespace {
// How the window shows the game's 16:9 frame, for mantra (movie_frame.h):
// the aspect mode, movies' own black bars removed with the cutscene bars, and
// the window's shape (SetGameWindowSize).
std::atomic<int> g_present_aspect{0};  // mantra_set_presentation's aspect
std::atomic<bool> g_movie_zoom{false};
std::atomic<uint32_t> g_window_width{0}, g_window_height{0};

void UpdatePresentation() {
  using SetPresentation = void (*)(int, int, double);
  static std::atomic<SetPresentation> set{nullptr};
  if (!set.load()) {
    set = MantraFunction<SetPresentation>(kMantraSetPresentation);
  }
  const uint32_t w = g_window_width.load(), h = g_window_height.load();
  if (SetPresentation f = set.load()) {
    f(g_present_aspect.load(), g_movie_zoom.load() ? 1 : 0, w && h ? double(w) / double(h) : 0.0);
  }
  // The upscaler enlarges the frame to the window's size.
  using SetWindowSize = void (*)(uint32_t, uint32_t);
  static std::atomic<SetWindowSize> set_size{nullptr};
  if (!set_size.load()) {
    set_size = MantraFunction<SetWindowSize>(kMantraSetWindowSize);
  }
  if (SetWindowSize f = set_size.load(); f && w && h) f(w, h);
}

// Integer scaling: the render resolution and whole multiples the renderer
// picks for the game's screen (upscale_pass.cpp IntegerFitScale: the
// picture / N, N from the asked-for resolution). False: integer scaling is
// off.
bool IntegerFit(const LauncherSettings& s, int& width, int& height, int& nx, int& ny) {
  if (!s.integer_scaling) return false;
  int ww = int(g_window_width.load()), wh = int(g_window_height.load());
  if (!ww || !wh) {  // before the game: the window, or the screen borderless
    ww = s.window_width > 0 ? s.window_width : 1280;
    wh = s.window_height > 0 ? s.window_height : 720;
    if (s.fullscreen && !s.exclusive) {
      int count = 0;
      SDL_DisplayID* displays = SDL_GetDisplays(&count);
      const SDL_DisplayID display = s.monitor > 0 && s.monitor <= count && displays
                                        ? displays[s.monitor - 1]
                                        : SDL_GetPrimaryDisplay();
      SDL_free(displays);
      if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display)) {
        ww = mode->w;
        wh = mode->h;
      }
    }
  }
  // The picture in the window (upscale_pass.cpp WindowPicture), and the
  // frame's width in game pixels (wider than 1280 in widescreen).
  int pw = ww, ph = wh, frame_w = 1280;
  if (s.aspect == AspectMode::kWidescreen) {
    frame_w = std::max(1280, int(std::lround(720.0 * ww / wh)));
  } else if (s.aspect != AspectMode::kStretch) {
    const double sx = ww / 1280.0, sy = wh / 720.0;
    const double k = s.aspect == AspectMode::kFill ? std::max(sx, sy) : std::min(sx, sy);
    pw = int(std::lround(1280 * k));
    ph = int(std::lround(720 * k));
  }
  const double fx = RenderScale(s), fy = RenderScaleY(s);
  const auto multiple = [](int picture, int guest, double factor) {
    return std::max(1, int(std::lround(picture / (guest * factor))));
  };
  ny = multiple(ph, 720, fy);
  nx = std::abs(fx - fy) < 1e-9 ? ny : multiple(pw, frame_w, fx);
  width = pw / nx;
  height = ph / ny;
  return true;
}

void ApplyPresentation(const LauncherSettings& s) {
  g_present_aspect = s.aspect == AspectMode::kFill         ? 1
                     : s.aspect == AspectMode::kStretch    ? 2
                     : s.aspect == AspectMode::kWidescreen ? 3
                                                           : 0;
  g_movie_zoom = s.no_letterbox;
  UpdatePresentation();
}
}  // namespace

// Widescreen, field of view, camera shake: the settings and the game
// window's size (SetGameWindowSize, with the presentation's), combined into the camera's projection
// scale (game/camera.h), Scaleform's layout (game/scaleform_layout.h) and
// mantra's movie placement (hud_layout.h).
namespace {
std::atomic<bool> g_widescreen{false};
std::atomic<double> g_hud_area{16.0 / 9.0};
std::atomic<int> g_movie_sides{0};

void UpdateWidescreen() {
  const uint32_t w = g_window_width.load(), h = g_window_height.load();
  const double aspect = g_widescreen.load() && w && h ? double(w) / double(h) : 0.0;
  game::SetWidescreenAspect(aspect);
  double scale_x = 1.0, scale_y = 1.0;
  if (aspect > 0.0) {
    constexpr double kGame = 16.0 / 9.0;
    if (aspect > kGame) scale_x = kGame / aspect;
    else scale_y = aspect / kGame;
  }
  // Through the loaded plugin, as RequestRenderScale.
  // Looked up until found: the settings are first applied before the GPU
  // plugin is loaded; the window watcher calls again once it is.
  // Scaleform draws its movies undistorted on the stretched picture itself.
  game::SetScaleformLayout(aspect > 0.0 ? aspect / (16.0 / 9.0) : 1.0, g_hud_area.load());
  using SetWidescreen = void (*)(double, double);
  using SetMovieSides = void (*)(int);
  static std::atomic<SetWidescreen> set{nullptr};
  static std::atomic<SetMovieSides> set_sides{nullptr};
  static std::atomic<void (*)(double)> show_framed{nullptr};
  if (!set.load() || !set_sides.load() || !show_framed.load()) {
    auto find = [](const char* name) { return platform::LoadedLibrarySymbol("rexgpu-mantra", name); };
    set = reinterpret_cast<SetWidescreen>(find(kMantraSetWidescreen));
    set_sides = reinterpret_cast<SetMovieSides>(find(kMantraSetMovieSides));
    show_framed = reinterpret_cast<void (*)(double)>(find(kMantraShowFramed));
  }
  // Eyecatches, the results and "to be continued" (Scaleform) fill the
  // sides the same way.
  game::SetEyecatchSides(g_movie_sides.load(), show_framed.load());
  if (SetMovieSides f = set_sides.load()) f(g_movie_sides.load());
  if (SetWidescreen f = set.load()) f(scale_x, scale_y);
}

void ApplyCameraSettings(const LauncherSettings& s) {
  game::SetCameraFov(s.fov);
  game::SetCameraShake(s.camera_shake);
  g_widescreen = s.aspect == AspectMode::kWidescreen;
  g_hud_area = kHudAreas[std::clamp(s.hud_area, 0, int(std::size(kHudAreas)) - 1)].aspect;
  g_movie_sides = std::clamp(s.movie_sides, 0, int(std::size(kMovieSides)) - 1);
  UpdateWidescreen();
}

// The presenter stretches the picture over the window.
bool StretchesPicture(AspectMode mode) {
  return mode == AspectMode::kStretch || mode == AspectMode::kWidescreen;
}
}  // namespace


ToastOptions ToastOptionsFrom(const LauncherSettings& s) {
  ToastOptions o;
  o.enabled = s.toasts;
  o.position = s.toast_position;
  o.size = s.toast_size / 100.0f;
  o.seconds = float(s.toast_seconds);
  return o;
}

void ApplyLauncherDefaults(const LauncherSettings& s) {
  SetIfUnset("vulkan_device", std::to_string(s.gpu));
  // The renderer (mantra) works without these, which the SDK's own Vulkan
  // renderer needs: memexport runs on the CPU (its vertex shaders only read),
  // rectangle lists are drawn without a geometry shader and wireframe falls
  // back to solid. Mali GPUs (e.g. G52) lack geometryShader and
  // vertexPipelineStoresAndAtomics, and would otherwise find no device.
  SetIfUnset("vulkan_require_vertex_pipeline_stores_and_atomics", "false");
  SetIfUnset("vulkan_require_geometry_shader", "false");
  SetIfUnset("vulkan_require_fill_mode_non_solid", "false");
  // Android always presents in step with the screen (FIFO): without it
  // (mailbox) the phone's driver queued frames up, and the picture fell
  // further and further behind, down to 1 fps on screen while the game ran
  // at 30. Android composes in step with the display anyway.
#ifdef __ANDROID__
  const bool vsync = true;
#else
  const bool vsync = s.vsync;
#endif
  SetIfUnset("vulkan_allow_present_mode_immediate", vsync ? "false" : "true");
  SetIfUnset("vulkan_allow_present_mode_mailbox", vsync ? "false" : "true");
  SetIfUnset("fullscreen", s.fullscreen ? "true" : "false");
  SetIfUnset("fullscreen_exclusive", s.exclusive ? "true" : "false");
  SetIfUnset("monitor", std::to_string(s.monitor));
  SetIfUnset("mnk_mode", s.keyboard ? "true" : "false");
  // A translation runs the game in the language whose files it replaces.
  if (s.language) SetIfUnset("user_language", std::to_string(GameLanguage(s.language)));
  if (s.window_width > 0 && s.window_height > 0) {
    SetIfUnset("window_width", std::to_string(s.window_width));
    SetIfUnset("window_height", std::to_string(s.window_height));
  }
  // Fit: 16:9 with black bars. Stretch: fill, distorted. Fill: let the
  // presenter crop the top and bottom (or sides) as far as needed.
  // Widescreen: stretched like Stretch, with the picture made for it.
  SetIfUnset("present_letterbox", StretchesPicture(s.aspect) ? "false" : "true");
  const bool crop = s.aspect == AspectMode::kFill;
  SetIfUnset("present_allow_overscan_cutoff", crop ? "true" : "false");
  if (crop) {
    SetIfUnset("present_safe_area_x", "1");
    SetIfUnset("present_safe_area_y", "1");
  }
  for (const auto& [flag, value] : s.binds) SetIfUnset(flag, value);
  // The launcher's own defaults for what launcher.cfg leaves out.
  {
    const bool mouse = MouseMode(s);
    if (!s.binds.count("mnk_mouse")) SetIfUnset("mnk_mouse", "true");
    for (const BindRow& row : kBindRows) {
      if (!s.binds.count(row.flag)) SetIfUnset(row.flag, BindDefault(row.flag, mouse));
    }
  }
  // The SDK's performance overlay gets no key (its F3 traces a frame), even
  // from an older launcher.cfg or the config TOML: it would take the key
  // first (the SDK runs the first bind that matches). Nor does its settings
  // overlay (F4): the launcher has the settings.
  for (auto& entry : rex::cvar::GetRegistry()) {
    if ((entry.name == "bind_debug_overlay" || entry.name == "bind_settings") && entry.setter) {
      entry.setter("");
    }
  }
  // The console: no key unless one was set in Controls › Keyboard.
  if (!s.binds.count("bind_console")) SetIfUnset("bind_console", "");
  SetIfUnset("left_stick_deadzone_percentage", std::to_string(s.deadzone_left));
  SetIfUnset("right_stick_deadzone_percentage", std::to_string(s.deadzone_right));
  // Controllers through (Controls > Controller): XInput only on Windows,
  // else SDL; Automatic also takes Android's keyboard-listed pads. At start
  // (the input system is made once); the input_backend flag still wins.
#if defined(_WIN32)
  SetIfUnset("input_backend", s.pad_backend == 2 ? "xinput" : "sdl");
#else
  SetIfUnset("input_backend", "sdl");
#endif
  input::SetKeyEventPadsEnabled(s.pad_backend == 0);
  input::SetPadMap(PadMapFrom(s));
  input::SetVibrationStrength(s.vibration);
  input::SetTurboControls(s.turbo);
  input::SetTouchMenus(s.touch_menus);
  input::SetMenuButtons(s.menu_button);
  input::SetTraceButtons(s.trace_button);
  game::SetFrameRateCap(s.fps_cap);
  ApplyCameraSettings(s);
  game::SetCutsceneBarsRemoved(s.no_letterbox);
  game::SetMatineeSmoothing(s.smooth_cutscenes);
  game::SetNativeBink(s.native_video);
  ApplyPresentation(s);
  // The game presents every second guest vblank, so above 30 fps the
  // (emulated) display needs twice the cap. The SDK reads the rate once when
  // the GPU starts, so it is the most any cap needs (240 Hz = 120 presents a
  // second); the cap itself (GetMaxTickRate) then changes live, 30 included.
  SetIfUnset("video_mode_refresh_rate", "240");
  // mantra reads it when it starts (vk_image.h RenderScaleUnits); in game,
  // ApplyLiveSettings changes it.
  // Unless the environment set it before the first call: the launcher's
  // process applies its start-up settings, and the game process (started by
  // Play) inherits the environment, so a stale value must not stay.
  if (!RenderScaleFromEnvironment()) {
    // "1.5", or "2x1" with the width and height apart (vk_image.cpp).
    std::string value;
    if (s.render_px_w > 0) {
      // A target size (vk_image.cpp): exact, where factors would be rounded.
      value = std::to_string(s.render_px_w) + "x" + std::to_string(s.render_px_h);
    } else if (RenderScaleYPercent(s) != s.render_scale) {
      value = std::to_string(RenderScale(s)) + "x" + std::to_string(RenderScaleY(s));
    } else if (s.render_scale != 100) {
      value = std::to_string(RenderScale(s));
    }
    platform::SetEnv("MANTRA_RENDER_SCALE", value.empty() ? nullptr : value.c_str());
  }
  // Read when mantra starts, then RequestUpscaler. The shell's value wins.
  static const bool upscaler_from_shell =
      std::getenv("MANTRA_UPSCALER") != nullptr && std::getenv("ASURA_UPSCALER_SET") == nullptr;
  if (!upscaler_from_shell) {
    platform::SetEnv("MANTRA_UPSCALER", std::to_string(s.upscaler).c_str());
    platform::SetEnv("MANTRA_SHARPNESS", std::to_string(s.sharpness).c_str());
    platform::SetEnv("MANTRA_FXAA", s.fxaa ? "1" : "0");
    platform::SetEnv("MANTRA_INTEGER_SCALING", s.integer_scaling ? "1" : "0");
    platform::SetEnv("ASURA_UPSCALER_SET", "1");
  }
  // Read when mantra starts. The shell's value wins, as for the render scale.
  if (!TextureResolutionFromEnvironment()) {
    platform::SetEnv("MANTRA_TEXTURE_RESOLUTION",
                     s.texture_resolution ? TextureResolutionName(s.texture_resolution) : nullptr);
  }
  // Texture filtering: the game's MaxAnisotropy (graphics_effects.cpp) doesn't
  // reach the samplers it sets up, so mantra applies the level itself
  // (texture_cache.cpp GetSampler): Low off, Medium 2x, High the game's own,
  // Ultra 16x. The shell's value wins.
  static const bool anisotropy_from_environment = std::getenv("MANTRA_ANISOTROPY") != nullptr;
  if (!anisotropy_from_environment) {
    const uint8_t filtering = s.graphics.quality[1];  // kGraphicsQualities["filtering"]
    platform::SetEnv("MANTRA_ANISOTROPY", filtering == game::kQualityLow      ? "1"
                                          : filtering == game::kQualityMedium ? "2"
                                          : filtering == game::kQualityUltra  ? "16"
                                                                              : nullptr);
  }
  SetToastOptions(ToastOptionsFrom(s));
  SetFpsCorner(s.fps_corner);
  // The game started by Play inherits it (its own settings set it live too).
  platform::SetEnv("MANTRA_TRACE_CAPTURE", s.trace_picture ? "1" : "0");
  SetTraceOptions({s.trace_notice, s.trace_notice_position, s.trace_picture});
  // Last: Settings > Advanced wins over the values set above.
  ApplyEnvironment(s);
}

bool ValidEnvName(const std::string& name) {
  if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0]))) return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
  });
}

void ApplyEnvironment(const LauncherSettings& s) {
  // Each name this set: whether it was set before, and to what.
  static std::map<std::string, std::pair<bool, std::string>> before;
  for (auto it = before.begin(); it != before.end();) {
    if (s.env.count(it->first)) {
      ++it;
      continue;
    }
    platform::SetEnv(it->first.c_str(), it->second.first ? it->second.second.c_str() : nullptr);
    it = before.erase(it);
  }
  for (const auto& [name, value] : s.env) {
    if (!before.count(name)) {
      const char* old = std::getenv(name.c_str());
      before[name] = {old != nullptr, old ? old : ""};
    }
    platform::SetEnv(name.c_str(), value.c_str());
    REXLOG_INFO("Advanced settings: {}={}", name, value);
  }
  // Enhancements > Sharp HUD, read when mantra starts. The shell's value and
  // Settings > Advanced win. ASURA_NATIVE_HUD_SET marks a value this set, so
  // the game Play starts (which inherits it) still follows the setting.
  static const bool native_hud_from_shell = std::getenv("MANTRA_NATIVE_HUD") != nullptr &&
                                            std::getenv("ASURA_NATIVE_HUD_SET") == nullptr;
  if (!native_hud_from_shell && !s.env.count("MANTRA_NATIVE_HUD")) {
    // Off with Integer scaling: the whole picture on one pixel grid.
    platform::SetEnv("MANTRA_NATIVE_HUD", s.native_hud && !s.integer_scaling ? "1" : "0");
    platform::SetEnv("ASURA_NATIVE_HUD_SET", "1");
  }
  // Enhancements > Smooth edges, the same way (ASURA_MSAA_SET).
  static const bool msaa_from_shell =
      std::getenv("MANTRA_MSAA") != nullptr && std::getenv("ASURA_MSAA_SET") == nullptr;
  if (!msaa_from_shell && !s.env.count("MANTRA_MSAA")) {
    platform::SetEnv("MANTRA_MSAA", s.msaa ? "1" : "0");
    platform::SetEnv("ASURA_MSAA_SET", "1");
  }
  // Enhancements › No image compression (Android), the same way.
  static const bool compression_from_shell = std::getenv("MANTRA_NO_COMPRESSION") != nullptr &&
                                             std::getenv("ASURA_NO_COMPRESSION_SET") == nullptr;
  if (!compression_from_shell && !s.env.count("MANTRA_NO_COMPRESSION")) {
    platform::SetEnv("MANTRA_NO_COMPRESSION", s.no_compression ? "1" : "0");
    platform::SetEnv("ASURA_NO_COMPRESSION_SET", "1");
  }
  // Enhancements > Rendering path, the same way: automatic leaves the choice
  // to mantra (render passes on Intel's Windows driver, else dynamic
  // rendering where the device has it).
  static const bool render_path_from_shell = std::getenv("MANTRA_FORCE_RENDER_PASS") != nullptr &&
                                             std::getenv("ASURA_RENDER_PATH_SET") == nullptr;
  if (!render_path_from_shell && !s.env.count("MANTRA_FORCE_RENDER_PASS")) {
    platform::SetEnv("MANTRA_FORCE_RENDER_PASS",
                     s.render_path == 1 ? "1" : s.render_path == 2 ? "0" : nullptr);
    platform::SetEnv("ASURA_RENDER_PATH_SET", "1");
  }
}

size_t ParseEnvText(const std::string& text, std::map<std::string, std::string>& env) {
  size_t read = 0;
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    auto trim = [](std::string& t) {
      const size_t a = t.find_first_not_of(" \t\r\n");
      const size_t b = t.find_last_not_of(" \t\r\n");
      t = a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
    };
    trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line.rfind("export ", 0) == 0) line = line.substr(7);
    if (line.rfind("env.", 0) == 0) line = line.substr(4);  // launcher.cfg lines
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string name = line.substr(0, eq), value = line.substr(eq + 1);
    trim(name);
    trim(value);
    if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') &&
        value.back() == value.front()) {
      value = value.substr(1, value.size() - 2);
    }
    if (!ValidEnvName(name)) continue;
    env[name] = value;
    ++read;
  }
  return read;
}

std::string EnvText(const std::map<std::string, std::string>& env) {
  std::string text;
  for (const auto& [name, value] : env) text += name + "=" + value + "\n";
  return text;
}

input::PadMap PadMapFrom(const LauncherSettings& s) {
  input::PadMap map = input::IdentityPadMap();
  for (const auto& [target, source] : s.pad) {
    const int t = input::PadControlFromName(target), from = input::PadControlFromName(source);
    if (t >= 0 && from >= 0) map[t] = uint8_t(from);
  }
  return map;
}

void UseWindowForLauncher() { SetIfUnset("fullscreen", "false"); }

void SetGameWindowSize(uint32_t width, uint32_t height) {
  bool changed = g_window_width.exchange(width) != width;
  changed |= g_window_height.exchange(height) != height;
  // Now and then anyway: mantra loads after the settings are first applied.
  static std::atomic<uint32_t> calls{0};
  if (changed) REXLOG_INFO("Game window: {}x{}", width, height);
  if (changed || (++calls & 7) == 0) {
    UpdatePresentation();
    UpdateWidescreen();
  }
}

void ApplyWindowSettings(const LauncherSettings& s) {
  if (s.window_width > 0 && s.window_height > 0) {
    SetLive("window_width", std::to_string(s.window_width));
    SetLive("window_height", std::to_string(s.window_height));
  }
  SetLive("present_letterbox", StretchesPicture(s.aspect) ? "false" : "true");
  SetLive("fullscreen_exclusive", s.exclusive ? "true" : "false");
  SetLive("fullscreen", s.fullscreen ? "true" : "false");
}

void ApplyLiveSettings(const LauncherSettings& s) {
  SetLive("mnk_mode", s.keyboard ? "true" : "false");
  for (const auto& [flag, value] : s.binds) SetLive(flag, value);
  {
    const bool mouse = MouseMode(s);
    if (!s.binds.count("mnk_mouse")) SetLive("mnk_mouse", "true");
    for (const BindRow& row : kBindRows) {
      if (!s.binds.count(row.flag)) SetLive(row.flag, BindDefault(row.flag, mouse));
    }
  }
  SetLive("left_stick_deadzone_percentage", std::to_string(s.deadzone_left));
  SetLive("right_stick_deadzone_percentage", std::to_string(s.deadzone_right));
  input::SetPadMap(PadMapFrom(s));
  input::SetVibrationStrength(s.vibration);
  input::SetTurboControls(s.turbo);
  input::SetTouchMenus(s.touch_menus);
  input::SetMenuButtons(s.menu_button);
  input::SetTraceButtons(s.trace_button);
  game::SetFrameRateCap(s.fps_cap);
  ApplyPresentation(s);  // movies' own bars follow no_letterbox at once
  ApplyCameraSettings(s);
  // no_letterbox, smooth_cutscenes and native_video apply at start only (ApplyStartup):
  // NeedsRestart.
  if (!RenderScaleFromEnvironment()) RequestRenderScale(RenderScale(s), RenderScaleY(s));
  if (std::getenv("ASURA_UPSCALER_SET")) {
    RequestUpscaler(s.upscaler, s.sharpness);
    RequestFxaa(s.fxaa);
    RequestIntegerScaling(s.integer_scaling);
  }
  SetToastOptions(ToastOptionsFrom(s));
  SetFpsCorner(s.fps_corner);
  SetTraceOptions({s.trace_notice, s.trace_notice_position, s.trace_picture});
  asura::game::RefreshKeyboardPrompts();  // the keys drawn follow the binds
}

bool NeedsRestart(const LauncherSettings& before, const LauncherSettings& after) {
  return before.gpu != after.gpu || before.vsync != after.vsync ||
         before.monitor != after.monitor ||
         (before.fullscreen && before.exclusive) != (after.fullscreen && after.exclusive) ||
         (before.aspect == AspectMode::kFill) != (after.aspect == AspectMode::kFill) ||
         before.no_letterbox != after.no_letterbox ||
         before.smooth_cutscenes != after.smooth_cutscenes || before.pad_backend != after.pad_backend ||
         before.discord_status != after.discord_status || before.native_video != after.native_video ||
         (before.native_hud && !before.integer_scaling) !=
             (after.native_hud && !after.integer_scaling) ||
         before.msaa != after.msaa ||
         before.no_compression != after.no_compression || before.render_path != after.render_path ||
         !(before.graphics == after.graphics) || before.env != after.env;
}

const LauncherDialog::GpuInfo* LauncherDialog::PlayGpu() const {
  if (settings_.gpu >= 0 && size_t(settings_.gpu) < gpus_.size()) return &gpus_[settings_.gpu];
  if (automatic_gpu_ >= 0 && size_t(automatic_gpu_) < gpus_.size()) return &gpus_[automatic_gpu_];
  return nullptr;
}

void ApplyOrangeAccent(ImGuiStyle& imgui_style, rex::ui::Style& ui_style) {
  // Same saturation and brightness, hue moved from green to the launcher's
  // orange (kAccent, about 15 degrees).
  auto orange = [](ImVec4& c) {
    float h, s, v;
    ImGui::ColorConvertRGBtoHSV(c.x, c.y, c.z, h, s, v);
    if (s < 0.2f || h < 0.17f || h > 0.50f) return;  // not green
    ImGui::ColorConvertHSVtoRGB(0.04f, s, v, c.x, c.y, c.z);
  };
  for (ImVec4& c : imgui_style.Colors) orange(c);
  auto& a = ui_style.achievements;
  for (ImVec4* c : {&a.unlocked_title, &a.unlocked_desc, &a.row_unlocked_bg, &a.progress_bar}) {
    orange(*c);
  }
  // The settings' lifecycle badges keep their traffic-light colors.
}

std::filesystem::path ShaderCachePath() {
  if (const char* env = std::getenv("MANTRA_SHADER_CACHE"); env && *env) return env;
  const auto root = GameCacheRoot();
  return root.empty() ? root : root / "mantra_shaders.mshc";
}

std::vector<std::filesystem::path> ShaderDumpDirs() {
  std::vector<std::filesystem::path> dirs;
  const auto cache = ShaderCachePath();
  if (!cache.empty()) dirs.push_back(cache.parent_path() / "shader_dumps");
  // Development: the repository's dumps (MANTRA_SHADER_DUMP=out/mantra_dumps),
  // from out/build/<preset>/.
  std::error_code ec;
  const auto repo = rex::filesystem::GetExecutableFolder().parent_path().parent_path() /
                    "mantra_dumps";
  if (std::filesystem::is_directory(repo, ec)) dirs.push_back(repo);
  return dirs;
}

// mantra_shadergen, next to the game.
std::filesystem::path ShadergenPath() {
#ifdef _WIN32
  return rex::filesystem::GetExecutableFolder() / "mantra_shadergen.exe";
#else
  return rex::filesystem::GetExecutableFolder() / "mantra_shadergen";
#endif
}

size_t ShadersNotInCache() {
  std::error_code ec;
  const auto cache = ShaderCachePath();
  const auto built = std::filesystem::last_write_time(cache, ec);
  if (ec) return 0;
  size_t count = 0;
  for (const auto& dir : ShaderDumpDirs()) {
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (entry.path().extension() == ".mc" && entry.last_write_time(ec) > built) ++count;
    }
  }
  return count;
}

// Downloadable content added after the cache was built (its shaders aren't in
// it). False without a cache: a build then takes them anyway.
bool DlcShadersMissing() {
  std::error_code ec;
  const auto built = std::filesystem::last_write_time(ShaderCachePath(), ec);
  if (ec) return false;
  const auto added = LatestDlcInstall(platform::FilesDir());
  return added && *added > built;
}

namespace {
std::filesystem::path g_log_dir, g_log_file;
bool g_logs_follow_files = false;  // the logs are in <Files folder>/logs (no --log_dir)
}  // namespace

void SetLogLocation(const std::filesystem::path& dir, const std::filesystem::path& file) {
  g_log_dir = dir;
  g_log_file = file;
  const auto files = platform::FilesDir();
  g_logs_follow_files = !files.empty() && dir.lexically_normal() == (files / "logs").lexically_normal();
}
// After a Files folder change, the new folder's logs: the game started by
// Play writes its log there (this process's own log stays where it was).
std::filesystem::path LogDirectory() {
  if (!g_logs_follow_files) return g_log_dir;
  const auto files = platform::FilesDir();
  return files.empty() ? g_log_dir : files / "logs";
}
const std::filesystem::path& LogFile() { return g_log_file; }

// The cache file's format version, 0 if missing or not a cache (read again
// when the file changes).
uint32_t ShaderCacheVersion() {
  namespace sc = mantra::shader_cache;
  static std::filesystem::path path;
  static std::filesystem::file_time_type time;
  static uint32_t version = 0;
  const auto cache = ShaderCachePath();
  std::error_code ec;
  const auto written = std::filesystem::last_write_time(cache, ec);
  if (ec) return 0;
  if (cache != path || written != time) {
    path = cache;
    time = written;
    version = 0;
    sc::CacheHeader header{};
    std::ifstream in(cache, std::ios::binary);
    if (in.read(reinterpret_cast<char*>(&header), sizeof(header)) &&
        std::memcmp(header.magic, sc::kMagic, 4) == 0) {
      version = header.version;
    }
  }
  return version;
}

// Shaders a stopped build saved in <cache>.partial (current version only),
// which the next build continues from; 0 if none.
int StoppedBuildShaders() {
  namespace sc = mantra::shader_cache;
  static std::filesystem::path path;
  static std::filesystem::file_time_type time;
  static int count = 0;
  const std::filesystem::path partial = ShaderCachePath().string() + ".partial";
  std::error_code ec;
  const auto written = std::filesystem::last_write_time(partial, ec);
  if (ec) return 0;
  if (partial != path || written != time) {
    path = partial;
    time = written;
    count = 0;
    sc::CacheHeader header{};
    std::ifstream in(partial, std::ios::binary);
    if (in.read(reinterpret_cast<char*>(&header), sizeof(header)) &&
        std::memcmp(header.magic, sc::kMagic, 4) == 0 && header.version == sc::kVersion) {
      count = int(header.entry_count);
    }
  }
  return count;
}

// Whether the cache works with these settings. Shaders don't depend on the
// settings themselves; only a render resolution other than the game's needs
// a cache from version 8 on (older ones misplace screen-space effects), and
// unequal width and height from version 12.
ShaderCacheFit ShaderCacheFitFor(const LauncherSettings& s) {
  namespace sc = mantra::shader_cache;
  const uint32_t version = ShaderCacheVersion();
  if (version < sc::kMinVersion || version > sc::kVersion) return ShaderCacheFit::kMissing;
  const bool apart = s.render_px_w > 0 ? s.render_px_w * 720 != s.render_px_h * 1280
                                        : RenderScaleYPercent(s) != s.render_scale;
  const bool scaled = s.render_px_w > 0 ? s.render_px_w != 1280 || s.render_px_h != 720
                                         : s.render_scale != 100;
  const uint32_t needed = apart    ? 12
                          : scaled ? 8
                                                                   : sc::kMinVersion;
  return version < needed ? ShaderCacheFit::kOutdated : ShaderCacheFit::kReady;
}

bool CanStartDirectly(const LauncherSettings& s) {
  std::error_code ec;
  if (s.game_data.empty() ||
      !std::filesystem::is_regular_file(std::filesystem::path(s.game_data) / "default.xex", ec)) {
    return false;
  }
  return !std::filesystem::is_regular_file(ShadergenPath(), ec) ||
         ShaderCacheFitFor(s) == ShaderCacheFit::kReady;
}

double RenderScale(const LauncherSettings& s) {
  return s.render_px_w > 0 ? s.render_px_w / 1280.0 : s.render_scale / 100.0;
}
int RenderScaleYPercent(const LauncherSettings& s) {
  return s.render_scale_y > 0 ? s.render_scale_y : s.render_scale;
}
double RenderScaleY(const LauncherSettings& s) {
  return s.render_px_h > 0 ? s.render_px_h / 720.0 : RenderScaleYPercent(s) / 100.0;
}

bool HaveGameFonts() { return HaveExtractedUiFonts(); }

// --- Shader cache build --------------------------------------------------------

void LauncherDialog::ShaderBuild::Start(const std::filesystem::path& tool,
                                        const std::filesystem::path& game,
                                        const std::filesystem::path& out,
                                        const std::vector<std::filesystem::path>& dumps,
                                        bool update, bool fresh) {
  Stop();
  stopping = false;
  this->out = out;
  std::error_code ec;
  std::filesystem::create_directories(out.parent_path(), ec);
  // --parent: it stops by itself once this launcher is gone (closed, killed).
  std::vector<std::string> args = {tool.string(), "--game", game.string(), "--out", out.string(),
                                   "--parent", std::to_string(platform::ProcessId())};
  if (fresh) args.push_back("--fresh");
  // Installed downloadable content: its shaders too.
  if (const auto dlc = DlcFolder(platform::FilesDir()); std::filesystem::is_directory(dlc, ec)) {
    args.push_back("--dlc");
    args.push_back(dlc.string());
  }
  for (const auto& dir : dumps) {
    args.push_back("--dumps");
    args.push_back(dir.string());
  }
  if (update) args.push_back("--update");
  if (std::string error; !process.Start(tool, args, /*capture_output=*/true, &error)) {
    std::lock_guard<std::mutex> lock(mutex);
    last_line = T("Could not start ") + tool.string() + ": " + error;
    state = kFailed;
    return;
  }
  state = kRunning;
  {
    std::lock_guard<std::mutex> lock(mutex);
    last_line = T("Starting...");
  }
  done = 0;
  total = 0;
  read = 0;
  packages = 0;
  reader = std::thread([this] {
    std::string line;
    char buffer[4096];
    for (;;) {
      const long n = process.Read(buffer, sizeof(buffer));
      if (n <= 0) break;
      for (long i = 0; i < n; ++i) {
        const char c = buffer[i];
        if (c == '\n' || c == '\r') {
          if (!line.empty()) {
            unsigned n = 0, m = 0;
            if (std::sscanf(line.c_str(), " translated %u/%u", &n, &m) == 2 && m) {
              done = int(n);
              total = int(m);
            } else if (std::sscanf(line.c_str(), " read %u/%u packages", &n, &m) == 2 && m) {
              read = int(n);
              packages = int(m);
            }
            std::lock_guard<std::mutex> lock(mutex);
            last_line = line;
          }
          line.clear();
        } else {
          line += c;
        }
      }
    }
    const platform::ExitStatus status = process.Wait();
    state = status.Ok()                        ? kDone
            : status.normal && status.code == 5 ? kStopped  // kExitStopped
                                                : kFailed;
  });
}

void LauncherDialog::ShaderBuild::RequestStop() {
  if (state != kRunning || stopping) return;
  std::ofstream(out.string() + ".stop") << "stop\n";
  stopping = true;
  stop_requested = std::chrono::steady_clock::now();
}

void LauncherDialog::ShaderBuild::Tick() {
  // It checks for the file a few times a second; saving takes a moment.
  if (state == kRunning && stopping &&
      std::chrono::steady_clock::now() - stop_requested > std::chrono::seconds(20)) {
    process.Kill();
    stopping = false;
  }
}

void LauncherDialog::ShaderBuild::Stop() {
  if (state == kRunning) {
    // Let it save its progress, briefly; then kill it.
    RequestStop();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (state == kRunning && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (state == kRunning) process.Kill();
  }
  if (reader.joinable()) reader.join();
  std::error_code ec;
  if (!out.empty()) std::filesystem::remove(out.string() + ".stop", ec);
}

LauncherDialog::ShaderBuild& LauncherDialog::SharedShaderBuild() {
  static ShaderBuild* build = new ShaderBuild;  // its thread may outlive any launcher
  return *build;
}

std::string LauncherDialog::ShaderBuild::Line() {
  std::lock_guard<std::mutex> lock(mutex);
  return last_line;
}

// --- Disc image extraction -------------------------------------------------------

void LauncherDialog::IsoExtract::Start(const std::filesystem::path& iso,
                                       const std::filesystem::path& out_dir) {
  Stop();
  cancel = false;
  done_bytes = 0;
  total_bytes = 0;
  out = out_dir;
  state = kRunning;
  {
    std::lock_guard<std::mutex> lock(mutex);
    message = T("Reading the disc image...");
  }
  worker = std::thread([this, iso, out_dir] {
    auto fail = [this](std::string text) {
      std::lock_guard<std::mutex> lock(mutex);
      message = std::move(text);
      state = kFailed;
    };
    rex::filesystem::DiscImageDevice device("\\Device\\LauncherDisc", iso);
    if (!device.Initialize() || !device.root()) {
      fail(T("Not an Xbox 360 game disc image: ") + iso.filename().string());
      return;
    }
    total_bytes = device.total_file_size();
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
      fail(T("Cannot create ") + out_dir.string() + ": " + ec.message());
      return;
    }
    const auto space = std::filesystem::space(out_dir, ec);
    if (!ec && space.available < total_bytes) {
      char text[160];
      std::snprintf(text, sizeof(text), T("Not enough free space: %s needed, %s free"),
                    FormatBytes(total_bytes).c_str(), FormatBytes(space.available).c_str());
      fail(text);
      return;
    }
    std::string error;
    asura::game::GameHashStore hashes(out_dir);
    std::function<bool(const rex::filesystem::Entry&, const std::filesystem::path&)> copy =
        [&](const rex::filesystem::Entry& dir, const std::filesystem::path& to) {
          for (const auto& child : dir.children()) {
            if (cancel) return false;
            const std::filesystem::path dest = to / child->name();
            if (child->attributes() & rex::filesystem::kFileAttributeDirectory) {
              std::filesystem::create_directories(dest, ec);
              if (!copy(*child, dest)) return false;
              continue;
            }
            {
              std::lock_guard<std::mutex> lock(mutex);
              message = child->path();
            }
            const auto& entry = static_cast<const rex::filesystem::DiscImageEntry&>(*child);
            const uint8_t* data = entry.mmap()->data() + entry.data_offset();
            std::ofstream file(dest, std::ios::binary | std::ios::trunc);
            asura::game::Sha1 sha;  // for the game file check (game/game_check.h)
            constexpr size_t kChunk = 8u << 20;
            for (size_t offset = 0; file && offset < entry.data_size(); offset += kChunk) {
              if (cancel) return false;
              const size_t n = std::min(kChunk, entry.data_size() - offset);
              file.write(reinterpret_cast<const char*>(data + offset), std::streamsize(n));
              sha.Update(data + offset, n);
              done_bytes += n;
            }
            file.close();
            if (!file) {
              error = T("Write failed: ") + dest.string();
              return false;
            }
            const auto relative = dest.lexically_relative(out_dir).generic_u8string();
            hashes.Set(std::string(relative.begin(), relative.end()), entry.data_size(),
                       asura::game::FileSeconds(dest), sha.HexDigest());
          }
          return true;
        };
    const bool copied = copy(*device.root(), out_dir);
    hashes.Save();  // what was written, also when stopped
    if (!copied) {
      fail(cancel ? std::string(T("Cancelled")) : error);
      return;
    }
    asura::game::RunGameFileCheck(out_dir);  // reads nothing: all hashed above
    if (!std::filesystem::is_regular_file(out_dir / "default.xex", ec)) {
      fail(T("The disc image has no default.xex"));
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      message = T("Done");
    }
    state = kDone;
  });
}

void LauncherDialog::IsoExtract::Stop() {
  cancel = true;
  if (worker.joinable()) worker.join();
}

std::string LauncherDialog::IsoExtract::Message() {
  std::lock_guard<std::mutex> lock(mutex);
  return message;
}

// --- Moving the Files folder ---------------------------------------------------

namespace {
// What moves with the Files folder: everything but launcher.cfg (when an
// unwritable launcher folder keeps it in the default folder, it names the
// Files folder and stays).
std::vector<std::filesystem::path> MovableFiles(const std::filesystem::path& folder) {
  std::vector<std::filesystem::path> out;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (entry.path().filename() == LauncherSettings::PathIn({}).filename()) continue;
    out.push_back(entry.path());
  }
  return out;
}
}  // namespace

void LauncherDialog::MoveFiles::Start(const std::filesystem::path& from,
                                      const std::filesystem::path& to) {
  Join();
  state = kRunning;
  worker = std::thread([this, from, to] {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(to, ec);
    int moved = 0, skipped = 0;
    std::string error;
    const std::vector<fs::path> entries = MovableFiles(from);
    for (const fs::path& source : entries) {
      const fs::path target = to / source.filename();
      {
        std::lock_guard<std::mutex> lock(mutex);
        message = source.filename().string();
      }
      if (fs::exists(fs::symlink_status(target, ec))) {
        ++skipped;  // the new folder has its own
        continue;
      }
      fs::rename(source, target, ec);
      if (ec) {
        // Another drive: copy, then remove the original.
        ec.clear();
        fs::copy(source, target, fs::copy_options::recursive | fs::copy_options::copy_symlinks,
                 ec);
        if (!ec) fs::remove_all(source, ec);
      }
      if (ec) {
        error = source.filename().string() + ": " + ec.message();
        break;
      }
      ++moved;
    }
    if (error.empty()) fs::remove(from, ec);  // only if it is empty now
    std::lock_guard<std::mutex> lock(mutex);
    if (!error.empty()) {
      message = error;
      state = kFailed;
      return;
    }
    char text[160];
    std::snprintf(text, sizeof(text), T("Moved %d items; %d were already there."), moved, skipped);
    message = text;
    state = kDone;
  });
}

void LauncherDialog::MoveFiles::Join() {
  if (worker.joinable()) worker.join();
}

std::string LauncherDialog::MoveFiles::Message() {
  std::lock_guard<std::mutex> lock(mutex);
  return message;
}

// --- Dialog ----------------------------------------------------------------------

namespace {
// The launcher's colors. Before the game: opaque, dark sidebar and parchment
// panel. Over the game (Esc in game): translucent black with light text, so
// the game shows through (UsePalette).
ImVec4 kBackground, kSidebar, kPanel, kPanelBand, kPanelText, kPanelTextDim, kField,
    kFieldHover, kPopup, kRestartMark, kLink, kUnlockedRow, kGood;
// The menu's side (the theme's, LauncherPalette): text, page buttons, and
// whether it is light (no band texture, the logo dark, black hover tints).
ImVec4 kSideText, kSideTextDim, kSideNotice, kButton, kButtonHover, kButtonSelected, kSideBorder;
bool kLightSide = false;
// A hover / press tint over the side: white on dark, black on light.
ImVec4 SideTint(float alpha) { return kLightSide ? ImVec4(0, 0, 0, alpha) : ImVec4(1, 1, 1, alpha); }
constexpr ImVec4 kAccent(0.80f, 0.33f, 0.18f, 1.0f);

// Before the game: the theme's (launcher_theme.h, Settings > System > Theme).
ImU32 kPadDim;
void UsePalette(bool over_game, const LauncherTheme& theme) {
  if (!over_game) {
    const LauncherPalette& p = theme.Palette();
    kBackground = p.background;
    kSidebar = p.sidebar;
    kSideText = p.side_text;
    kSideTextDim = p.side_text_dim;
    kSideNotice = p.side_notice;
    kButton = p.side_button;
    kButtonHover = p.side_button_hover;
    kButtonSelected = p.side_button_selected;
    kSideBorder = p.side_border;
    kLightSide = p.light_side;
    kPanel = p.panel;
    kPanelBand = p.panel_band;
    kPanelText = p.panel_text;
    kPanelTextDim = p.panel_text_dim;
    kField = p.field;
    kFieldHover = p.field_hover;
    kPopup = p.popup;
    kRestartMark = p.restart_mark;
    kLink = p.link;
    kUnlockedRow = p.unlocked_row;
    kPadDim = p.pad_dim;
    kGood = p.good;
  } else {
    kBackground = ImVec4(0.0f, 0.0f, 0.0f, 0.55f);
    kSidebar = ImVec4(0.0f, 0.0f, 0.0f, 0.35f);
    // The side over the game: light text, the dark side's buttons.
    kSideText = ImVec4(0.92f, 0.90f, 0.86f, 1.0f);
    kSideTextDim = ImVec4(0.62f, 0.60f, 0.58f, 1.0f);
    kSideNotice = ImVec4(0.95f, 0.55f, 0.40f, 1.0f);
    kButton = ImVec4(0.20f, 0.20f, 0.21f, 1.0f);
    kButtonHover = ImVec4(0.28f, 0.28f, 0.30f, 1.0f);
    kButtonSelected = ImVec4(0.36f, 0.30f, 0.24f, 1.0f);
    kSideBorder = ImVec4(0.32f, 0.32f, 0.34f, 1.0f);
    kLightSide = false;
    kPanel = ImVec4(0.0f, 0.0f, 0.0f, 0.30f);
    kPanelBand = ImVec4(0.0f, 0.0f, 0.0f, 0.45f);
    kPanelText = ImVec4(0.93f, 0.91f, 0.87f, 1.0f);
    kPanelTextDim = ImVec4(0.72f, 0.69f, 0.64f, 1.0f);
    kField = ImVec4(1.0f, 1.0f, 1.0f, 0.13f);
    kFieldHover = ImVec4(1.0f, 1.0f, 1.0f, 0.22f);
    kPopup = ImVec4(0.10f, 0.10f, 0.11f, 0.96f);  // lists drawn over fields stay readable
    kRestartMark = ImVec4(1.0f, 0.48f, 0.32f, 1.0f);
    kLink = ImVec4(1.0f, 0.58f, 0.40f, 1.0f);
    kUnlockedRow = ImVec4(1.0f, 0.97f, 0.88f, 0.12f);
    kPadDim = IM_COL32(255, 255, 255, 30);
    kGood = ImVec4(0.58f, 0.86f, 0.52f, 1.0f);
  }
}
const bool kPaletteSet = (UsePalette(false, LauncherThemeFor("")), true);

ImU32 U32(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }

}  // namespace

LauncherDialog::LauncherDialog(rex::ui::ImGuiDrawer* drawer,
                               rex::ui::ImmediateDrawer* immediate_drawer, rex::ui::Window* window,
                               ImFont* font, ImFont* title_font, LauncherSettings settings,
                               std::filesystem::path settings_path,
                               std::filesystem::path user_data_root,
                               std::function<void(std::function<void()>)> call_in_ui_thread_deferred,
                               std::function<void()> on_relaunch)
    : rex::ui::ImGuiDialog(drawer),
      immediate_drawer_(immediate_drawer),
      window_(window),
      font_(font),
      title_font_(title_font ? title_font : font),
      settings_(std::move(settings)),
      settings_path_(std::move(settings_path)),
      user_data_root_(std::move(user_data_root)),
      call_in_ui_thread_deferred_(std::move(call_in_ui_thread_deferred)),
      on_relaunch_(std::move(on_relaunch)) {
  fonts_at_start_ = HaveGameFonts();
  SetLauncherLanguage(settings_.language);
  logo_ = LoadImage(GameUiFile("logo.png"));
  if (!logo_.texture) logo_ = LoadImage(GameUiFile("launcher_logo.png"));
  panel_ = LoadImage(GameUiFile("launcher_background.png"));
  button_ = LoadImage(GameUiFile("menu_button.png"), true);
  title_ = LoadImage(GameUiFile("launcher_title.png"));
  std::snprintf(game_data_buffer_, sizeof(game_data_buffer_), "%s", settings_.game_data.c_str());
  files_at_start_ = platform::FilesDir();
  std::snprintf(files_folder_buffer_, sizeof(files_folder_buffer_), "%s",
                files_at_start_.string().c_str());
  // GPUs in the order the SDK numbers them (vulkan_device), and the one it
  // picks on its own: the first with the most of the preferred features
  // (VulkanProvider::Create).
  if (auto instance = rex::ui::vulkan::VulkanInstance::Create(false, false)) {
    std::vector<VkPhysicalDevice> devices;
    instance->EnumeratePhysicalDevices(devices);
    const auto& ifn = instance->functions();
    const bool want_gs = FlagValue("vulkan_prefer_geometry_shader") == "true";
    const bool want_fs = FlagValue("vulkan_prefer_fragment_stores_and_atomics") == "true";
    const bool want_vs = FlagValue("vulkan_prefer_vertex_pipeline_stores_and_atomics") == "true";
    const bool want_fill = FlagValue("vulkan_prefer_fill_mode_non_solid") == "true";
    int best_score = -1;
    for (VkPhysicalDevice device : devices) {
      VkPhysicalDeviceProperties properties;
      ifn.vkGetPhysicalDeviceProperties(device, &properties);
      VkPhysicalDeviceFeatures features = {};
      ifn.vkGetPhysicalDeviceFeatures(device, &features);
      const int score = (want_gs && features.geometryShader) +
                        (want_fs && features.fragmentStoresAndAtomics) +
                        (want_vs && features.vertexPipelineStoresAndAtomics) +
                        (want_fill && features.fillModeNonSolid);
      if (score > best_score) {
        best_score = score;
        automatic_gpu_ = int(gpus_.size());
      }
      GpuInfo gpu{properties.deviceName};
      const uint32_t api = properties.apiVersion;
      gpu.vulkan = std::to_string(VK_API_VERSION_MAJOR(api)) + "." +
                   std::to_string(VK_API_VERSION_MINOR(api)) + "." +
                   std::to_string(VK_API_VERSION_PATCH(api));
      // The driver's own name and version (Vulkan 1.2), for About.
      if (api >= VK_API_VERSION_1_2 && ifn.vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceDriverProperties driver = {};
        driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 properties2 = {};
        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties2.pNext = &driver;
        ifn.vkGetPhysicalDeviceProperties2(device, &properties2);
        gpu.driver = std::string(driver.driverName) + " " + driver.driverInfo;
        gpu.intel_windows = driver.driverID == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS;
      }
      // Dynamic rendering as the SDK enables it: the Vulkan 1.3 feature, or
      // the extension before 1.3 (VulkanDevice).
      if (api >= VK_API_VERSION_1_3 && ifn.vkGetPhysicalDeviceFeatures2) {
        VkPhysicalDeviceVulkan13Features features13 = {};
        features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceFeatures2 features2 = {};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &features13;
        ifn.vkGetPhysicalDeviceFeatures2(device, &features2);
        gpu.dynamic_rendering = features13.dynamicRendering;
      } else {
        uint32_t count = 0;
        ifn.vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> extensions(count);
        ifn.vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data());
        for (const VkExtensionProperties& e : extensions) {
          gpu.dynamic_rendering |=
              std::strcmp(e.extensionName, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) == 0;
        }
      }
      // BC1-BC5 sampled as they are (texture_cache.cpp); without them,
      // Automatic texture resolution lowers decoded textures when short.
      for (VkFormat format : {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK,
                              VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK,
                              VK_FORMAT_BC5_UNORM_BLOCK}) {
        VkFormatProperties format_properties = {};
        ifn.vkGetPhysicalDeviceFormatProperties(device, format, &format_properties);
        gpu.bc_textures &= (format_properties.optimalTilingFeatures &
                            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
      }
      auto note = [&](VkBool32 have, const char* name) {
        if (!have) gpu.missing += std::string(gpu.missing.empty() ? "" : ", ") + name;
      };
      note(features.geometryShader, "geometry shaders");
      note(features.vertexPipelineStoresAndAtomics, "vertex stores");
      note(features.fillModeNonSolid, "wireframe");
      gpus_.push_back(std::move(gpu));
    }
  }
  if (window_) {
    window_->AddListener(this);
    // Above the ImGui drawer (64) so key presses for rebinding come here first.
    window_->AddInputListener(this, 1000);
  }
  if (!GameDataValid()) {
    page_ = Page::kSaves;
    saves_tab_request_ = kSavesFolders;
  }
  StartAssetJob();
}

void LauncherDialog::SetInGame(std::function<bool(const LauncherSettings&)> needs_restart,
                               std::function<void(const LauncherSettings&, bool)> on_resume,
                               std::function<void(const LauncherSettings&)> on_change) {
  in_game_needs_restart_ = std::move(needs_restart);
  on_resume_ = std::move(on_resume);
  on_change_ = std::move(on_change);
  // Over the game the drawer starts closed: the home screen's menu is for
  // starting it, and the page under it is what was opened for.
  drawer_open_ = false;
  opened_settings_ = settings_;
  opened_serialized_ = settings_.Serialize();
  live_applied_ = opened_serialized_;
}

LauncherDialog::~LauncherDialog() {
  // Closed, not crashed: the settings work (an import's guard, launcher.h).
  StartedWithSettings(settings_path_);
  if (window_) {
    window_->RemoveInputListener(this);
    window_->RemoveListener(this);
  }
  if (!OverGame()) shader_build_.Stop();  // over the game: see SharedShaderBuild
  iso_extract_.Stop();
  move_files_.Join();
  report_job_.Join();
  backup_job_.progress.cancel = true;
  backup_job_.Join();
  backup_measure_.Join();
  dlc_job_.progress.cancel = true;
  dlc_job_.Join();
  asset_job_.Join();
  ClosePad();
  if (pad_subsystem_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
  for (SDL_Gamepad* pad : nav_pads_) SDL_CloseGamepad(pad);
  if (nav_subsystem_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

const LauncherDialog::Image* LauncherDialog::PadArtFile(const PadStyle& style, const char* file) {
  if (!file) return nullptr;
  const std::string key = std::string(style.ArtFolder()) + "/" + file;
  auto it = pad_art_.find(key);
  if (it == pad_art_.end()) {
    it = pad_art_.emplace(key, LoadImage(platform::ExePath().parent_path() / "assets" / "buttons" /
                                         style.ArtFolder() / (std::string(file) + ".png"))).first;
  }
  return it->second.texture ? &it->second : nullptr;
}

const LauncherDialog::Image* LauncherDialog::PadArt(int control) {
  const PadStyle& style = PadStyleFor(settings_.button_prompts == game::kButtonsPs3);
  return PadArtFile(style, style.Art(control));
}

const LauncherDialog::Image* LauncherDialog::PadArtFor(int control) {
  const PadStyle& style = PadStyleFor(settings_.button_prompts == game::kButtonsPs3);
  if (control == kGuideArt) return PadArtFile(style, style.GuideArt());
  if (control >= kStickArt && control < kStickArt + 8) {
    return PadArt(control < kStickArt + 4 ? input::kPadLS : input::kPadRS);
  }
  if (control >= input::kPadUp && control <= input::kPadRight) {
    return PadArtFile(style, style.DpadArt(control - input::kPadUp));
  }
  return control >= 0 && control < input::kPadControlCount ? PadArt(control) : nullptr;
}

const LauncherDialog::Image* LauncherDialog::KeyArt(const std::string& key) {
  if (key.empty()) return nullptr;
  const std::string id = "keyboard/" + key;
  auto it = pad_art_.find(id);
  if (it == pad_art_.end()) {
    // Kenney's keys (assets/buttons/keyboard/<key name>.png, the binds' names).
    it = pad_art_.emplace(id, LoadImage(platform::ExePath().parent_path() / "assets" / "buttons" /
                                        "keyboard" / (key + ".png"))).first;
  }
  return it->second.texture ? &it->second : nullptr;
}

float LauncherDialog::ArtWidth(const Image* image, float height) {
  if (!image) return 0;
  const float vw = image->width * (image->uv1.x - image->uv0.x);
  const float vh = image->height * (image->uv1.y - image->uv0.y);
  return vw > 0 && vh > 0 ? vw * height / vh : 0;
}

bool LauncherDialog::DrawArt(ImDrawList* draw, const Image* image, ImVec2 at, float height, float alpha) {
  const float w = ArtWidth(image, height);
  if (w <= 0) return false;
  draw->AddImage(reinterpret_cast<ImTextureID>(image->texture.get()), at, ImVec2(at.x + w, at.y + height),
                 image->uv0, image->uv1, IM_COL32(255, 255, 255, int(255 * alpha * ImGui::GetStyle().Alpha)));
  return true;
}

void LauncherDialog::DrawRowArt(int control, ImVec2 p, float side, float scale) {
  const Image* image = control == kTraceArt ? nullptr : PadArtFor(control);
  if (!image && control != kTraceArt) return;
  // On a dark square backing, as Android's (icon_backing): the white glyphs
  // (LT, RB, the sticks) fade into the rows otherwise.
  const float alpha = ImGui::GetStyle().Alpha;
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(p, ImVec2(p.x + side, p.y + side), IM_COL32(24, 20, 17, int(235 * alpha)), 5 * scale);
  const float inner = side - 8 * scale;  // 4 of padding each side
  if (control == kTraceArt) {
    // A camera: the body, the bump on top, the lens.
    const ImU32 white = IM_COL32(255, 255, 255, int(235 * alpha));
    const float w = inner * 0.86f, h = inner * 0.6f;
    const ImVec2 c(p.x + side * 0.5f, p.y + side * 0.5f + inner * 0.06f);
    const ImVec2 a(c.x - w * 0.5f, c.y - h * 0.5f), b(c.x + w * 0.5f, c.y + h * 0.5f);
    const float t = std::max(1.5f, 2.2f * scale);
    draw->AddRectFilled(ImVec2(c.x - w * 0.2f, a.y - h * 0.22f), ImVec2(c.x + w * 0.2f, a.y + t), white,
                        2 * scale, ImDrawFlags_RoundCornersTop);
    draw->AddRect(a, b, white, 3 * scale, 0, t);
    draw->AddCircle(c, h * 0.3f, white, 24, t);
    draw->AddCircleFilled(ImVec2(b.x - w * 0.14f, a.y + h * 0.2f), t * 0.7f, white, 8);
    return;
  }
  // A stick's direction: the stick a little smaller, moved away from an
  // arrow on that side (Kenney's pack here has no direction art).
  const int dir = control >= kStickArt && control < kStickArt + 8 ? (control - kStickArt) % 4 : -1;
  const float fit = dir >= 0 ? inner * 0.74f : inner;
  const float w = std::min(ArtWidth(image, fit), fit);
  const float size = fit * (w / std::max(1.0f, ArtWidth(image, fit)));
  static constexpr float kDx[] = {0, 0, -1, 1}, kDy[] = {-1, 1, 0, 0};
  const float shift = dir >= 0 ? (inner - fit) * 0.5f : 0.0f;
  const ImVec2 c(p.x + side * 0.5f - (dir >= 0 ? kDx[dir] * shift : 0),
                 p.y + side * 0.5f - (dir >= 0 ? kDy[dir] * shift : 0));
  DrawArt(draw, image, ImVec2(c.x - w * 0.5f, c.y - size * 0.5f), size);
  if (dir >= 0) {
    const float a = side * 0.13f;  // the arrow's half width
    const ImVec2 tip(p.x + side * 0.5f + kDx[dir] * (side * 0.5f - 3 * scale),
                     p.y + side * 0.5f + kDy[dir] * (side * 0.5f - 3 * scale));
    const ImVec2 base(tip.x - kDx[dir] * a * 1.1f, tip.y - kDy[dir] * a * 1.1f);
    const ImVec2 n(-kDy[dir] * a, kDx[dir] * a);
    ImVec4 col = kAccent;
    col.w *= alpha;
    draw->AddTriangleFilled(tip, ImVec2(base.x + n.x, base.y + n.y), ImVec2(base.x - n.x, base.y - n.y),
                            U32(col));
  }
}

void LauncherDialog::RowArt(int control, float scale) {
  // In a column of its own width, so the names line up with or without art.
  const float h = ImGui::GetFrameHeight();
  DrawRowArt(control, ImGui::GetCursorScreenPos(), h, scale);
  ImGui::Dummy(ImVec2(h, h));
  ImGui::SameLine(0, 6 * scale);
}

bool LauncherDialog::BoxRow(const char* id, int control, const char* name, const std::string& value,
                            RowTone tone, int live, float scale) {
  const float h = std::max(44 * scale, ImGui::GetFrameHeight() + 12 * scale);
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h), ImGuiButtonFlags_EnableNav);
  const bool hovered = ImGui::IsItemHovered();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 end(p.x + w, p.y + h);
  draw->AddRectFilled(p, end, U32(hovered || ImGui::IsItemActive() ? kFieldHover : kField));
  ImVec4 edge = kPanelText;
  edge.w = 0.2f;
  draw->AddRect(p, end, U32(edge));
  const float pad = 12 * scale, side = h - 10 * scale;
  float x = p.x + pad;
  if (control >= 0)
    DrawRowArt(control, ImVec2(x, p.y + (h - side) * 0.5f), side, scale);
  x += side + 12 * scale;  // the names line up with or without art
  const float th = ImGui::GetTextLineHeight();
  const float ty = p.y + (h - th) * 0.5f;
  // The dot, lit while held, at the right; the input left of it.
  float right = end.x - pad;
  if (live >= 0) {
    ImVec4 off = kPanelText;
    off.w = 0.18f;
    draw->AddCircleFilled(ImVec2(right - 6 * scale, p.y + h * 0.5f), 6 * scale,
                          U32(live ? kAccent : off), 16);
    right -= 24 * scale;
  }
  const ImVec2 vs = ImGui::CalcTextSize(value.c_str());
  const ImVec4 value_col = tone == RowTone::kListening ? kAccent
                           : tone == RowTone::kDim     ? kPanelTextDim
                                                       : kPanelText;
  draw->PushClipRect(ImVec2(x, p.y), ImVec2(right, end.y), true);
  draw->AddText(ImVec2(std::max(right - vs.x, x + (right - x) * 0.5f), ty), U32(value_col), value.c_str());
  draw->AddText(ImVec2(x, ty), U32(kPanelText), name);
  draw->PopClipRect();
  return clicked;
}

bool LauncherDialog::KeysButton(const char* id, const std::string& keys, const std::string& text,
                                float scale, ImVec2 size) {
  const bool clicked = ImGui::Button(id, size);
  // Over it: each key's art (Kenney's; "Shift+W" both keys), then the text
  // when a key has none, or the binding has more than the art shows.
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const float h = (b.y - a.y) * 0.94f;
  const float pad = 6 * scale;
  float x = a.x + pad;
  bool all_art = !keys.empty();
  std::vector<const Image*> art;
  for (size_t start = 0; !keys.empty() && start <= keys.size();) {
    size_t plus = keys.find('+', start + 1);  // "+" alone (the key) stays a key
    if (plus == std::string::npos) plus = keys.size();
    std::string part = keys.substr(start, plus - start);
    while (!part.empty() && part.front() == ' ') part.erase(part.begin());
    while (!part.empty() && part.back() == ' ') part.pop_back();
    const Image* image = KeyArt(part);
    if (!image) all_art = false;
    art.push_back(image);
    start = plus + 1;
  }
  ImGui::PushClipRect(a, b, true);
  if (all_art) {
    // Kenney's light keys on a dark backing: they'd fade into the light buttons.
    const float y = a.y + (b.y - a.y - h) * 0.5f;
    const ImU32 backing = IM_COL32(24, 20, 17, int(235 * ImGui::GetStyle().Alpha));
    for (const Image* image : art) {
      const float w = ArtWidth(image, h);
      if (w <= 0) continue;
      draw->AddRectFilled(ImVec2(x - 1 * scale, y), ImVec2(x + w + 1 * scale, y + h), backing, 4 * scale);
      DrawArt(draw, image, ImVec2(x, y), h);
      x += w + 4 * scale;
    }
  }
  const std::string shown = all_art ? text.substr(std::min(text.size(), keys.size())) : text;
  if (!shown.empty()) {
    const ImVec2 ts = ImGui::CalcTextSize(shown.c_str());
    const float tx = all_art ? x + 4 * scale : a.x + std::max(pad, (b.x - a.x - ts.x) * 0.5f);
    draw->AddText(ImVec2(tx, a.y + (b.y - a.y - ts.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());
  }
  ImGui::PopClipRect();
  return clicked;
}

LauncherDialog::Image LauncherDialog::LoadImage(const std::filesystem::path& path, bool repeat) {
  Image image;
  std::ifstream file(path, std::ios::binary);
  if (!file || !immediate_drawer_) return image;
  const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), {});
  int w = 0, h = 0, channels = 0;
  unsigned char* rgba = nullptr;
  // Raw pixels from game_assets ("RGBA", u32 width, u32 height), else an image file.
  const bool raw = bytes.size() >= 12 && std::memcmp(bytes.data(), "RGBA", 4) == 0;
  if (raw) {
    uint32_t rw = 0, rh = 0;
    std::memcpy(&rw, bytes.data() + 4, 4);
    std::memcpy(&rh, bytes.data() + 8, 4);
    if (rw == 0 || rh == 0 || rw > 8192 || rh > 8192 || bytes.size() < 12 + size_t(rw) * rh * 4) {
      return image;
    }
    w = int(rw);
    h = int(rh);
    rgba = const_cast<unsigned char*>(bytes.data() + 12);
  } else {
    rgba = stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &channels, 4);
  }
  if (!rgba) return image;
  // Near-transparent pixels cleared: the logo's faint haze (alpha < 8)
  // showed as a box around it once tinted dark on the Light theme.
  std::vector<unsigned char> cleared;
  if (raw) {
    cleared.assign(rgba, rgba + size_t(w) * h * 4);
    rgba = cleared.data();
  }
  for (size_t i = 3; i < size_t(w) * h * 4; i += 4) {
    if (rgba[i] < 8) rgba[i - 3] = rgba[i - 2] = rgba[i - 1] = rgba[i] = 0;
  }
  image.texture = immediate_drawer_->CreateTexture(
      uint32_t(w), uint32_t(h), rex::ui::ImmediateTextureFilter::kLinear, repeat, rgba);
  // Bounds of the visible pixels, so art with transparent margins (a logo)
  // can be laid out by what shows.
  int x0 = w, y0 = h, x1 = -1, y1 = -1;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      if (rgba[(size_t(y) * w + x) * 4 + 3] < 8) continue;
      x0 = std::min(x0, x);
      x1 = std::max(x1, x);
      y0 = std::min(y0, y);
      y1 = std::max(y1, y);
    }
  }
  if (!raw) stbi_image_free(rgba);
  image.width = float(w);
  image.height = float(h);
  if (x1 >= x0 && y1 >= y0) {
    image.uv0 = ImVec2(float(x0) / w, float(y0) / h);
    image.uv1 = ImVec2(float(x1 + 1) / w, float(y1 + 1) / h);
  }
  return image;
}

// The list read from default.xex (game_assets.h), with the unlocks the SDK
// saves in the profile's folder (AchievementUnlockFiles).
rex::system::AchievementEvent LauncherDialog::ToastSample() {
  if (!achievements_loaded_) LoadAchievements();
  rex::system::AchievementEvent event;
  if (!achievements_.empty()) {
    const Achievement& a = achievements_.front();
    event.achievement.id = a.id;
    event.achievement.label = a.name;
    event.achievement.gamerscore = a.gamerscore;
    event.achievement.icon_path = (AchievementCacheDir() / (std::to_string(a.id) + ".png")).string();
  } else {
    event.achievement.label = T("Achievement name");
    event.achievement.gamerscore = 20;
  }
  return event;
}

// A slot not in use (Achievements' save chooser): its own file; else the
// profiles' files in the Files folder.
std::vector<std::filesystem::path> LauncherDialog::ShownAchievementFiles() {
  std::vector<std::filesystem::path> files;
  for (const SlotView& view : slots_) {
    if (!achievements_slot_.empty() && view.slot.id == achievements_slot_ && !view.slot.active) {
      files.push_back(view.slot.achievements);
    }
  }
  if (files.empty()) {
    achievements_slot_.clear();
    files = AchievementUnlockFiles(platform::FilesDir(), kTitleId);
  }
  return files;
}

bool LauncherDialog::DrawResetAchievementsConfirm(float scale) {
  bool confirmed = false;
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(viewport->Size.x * 0.9f, FLT_MAX));
  ImGui::PushFont(font_, 22.0f * scale);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * scale, 22 * scale));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.11f, 0.10f, 0.10f, 0.98f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.55f));
  if (ImGui::BeginPopupModal("##reset_achievements", nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(T("Reset the achievements?"));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() +
                           std::min(460 * scale, viewport->Size.x * 0.8f));
    HintText("%s", T("They lock again here, to earn again in game. The save, its progress and "
                     "the game's own achievements stay."));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::Spacing();
    const float w = 180 * scale;
    if (ImGui::Button((std::string(T("Reset")) + "##reset_yes").c_str(), ImVec2(w, 0))) {
      ImGui::CloseCurrentPopup();
      confirmed = true;
    }
    ImGui::SameLine();
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();  // Enter = Cancel
    const bool back = ImGui::IsKeyPressed(ImGuiKey_Escape) ||
                      ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight);
    if (ImGui::Button((std::string(T("Cancel")) + "##reset_no").c_str(), ImVec2(w, 0)) || back) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar();
  ImGui::PopFont();
  return confirmed;
}

void LauncherDialog::LoadAchievements() {
  achievements_loaded_ = true;
  achievements_.clear();
  const auto dir = AchievementCacheDir();
  std::ifstream tsv(dir / "achievements.tsv");
  if (!tsv) return;
  std::string line;
  std::vector<std::string> header;
  auto split = [](const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    std::string field;
    while (std::getline(in, field, '\t')) out.push_back(field);
    return out;
  };
  if (std::getline(tsv, line)) header = split(line);
  auto column = [&](const char* name) {
    const auto it = std::find(header.begin(), header.end(), name);
    return it == header.end() ? -1 : int(it - header.begin());
  };
  const int c_id = column("id"), c_gs = column("gamerscore"), c_name = column("name"),
            c_desc = column("description"), c_locked = column("locked_description");
  while (std::getline(tsv, line)) {
    const auto f = split(line);
    auto get = [&](int c) { return c >= 0 && size_t(c) < f.size() ? f[c] : std::string(); };
    Achievement a;
    a.id = uint32_t(std::strtoul(get(c_id).c_str(), nullptr, 10));
    if (!a.id) continue;
    a.gamerscore = uint32_t(std::strtoul(get(c_gs).c_str(), nullptr, 10));
    a.name = get(c_name);
    a.description = get(c_desc);
    a.locked_description = get(c_locked);
    // The XDBF's locked texts are "<String Placeholder>" for most entries.
    if (a.locked_description.empty() || a.locked_description[0] == '<') {
      a.locked_description = a.description;
    }
    a.icon = LoadImage(dir / (std::to_string(a.id) + ".png"));
    achievements_.push_back(std::move(a));
  }
  // [unlocked.<id>] / filetime = <FILETIME>, in the profiles' files (one in
  // practice; with several, an achievement any of them unlocked, earliest).
  // The launcher's record when there is one (game_assets.h).
  for (const auto& path : ShownAchievementFiles()) {
    std::ifstream unlocks(ShownAchievementFile(path));
    Achievement* current = nullptr;
    while (unlocks && std::getline(unlocks, line)) {
      uint32_t id = 0;
      unsigned long long filetime = 0;
      if (std::sscanf(line.c_str(), "[unlocked.%u]", &id) == 1) {
        current = nullptr;
        for (auto& a : achievements_) {
          if (a.id == id) current = &a;
        }
        if (current && !current->unlocked_filetime) current->unlocked_filetime = 1;
      } else if (current && std::sscanf(line.c_str(), "filetime = %llu", &filetime) == 1 &&
                 filetime > 1 &&
                 (current->unlocked_filetime <= 1 || filetime < current->unlocked_filetime)) {
        current->unlocked_filetime = filetime;
      }
    }
  }
  // Most recent unlocks first (unknown dates after them), then the locked ones
  // in the game's order.
  std::stable_sort(achievements_.begin(), achievements_.end(),
                   [](const Achievement& a, const Achievement& b) {
                     return a.unlocked_filetime > b.unlocked_filetime;
                   });
}

bool LauncherDialog::GameDataValid() const {
  std::error_code ec;
  const std::filesystem::path root = settings_.game_data;
  return !root.empty() && std::filesystem::is_regular_file(root / "default.xex", ec);
}

void LauncherDialog::SetGameData(const std::string& path) {
  settings_.game_data = path;
  std::snprintf(game_data_buffer_, sizeof(game_data_buffer_), "%s", path.c_str());
  message_.clear();
  SaveSettings();
  StartAssetJob();
}

void LauncherDialog::SetBind(const std::string& flag, const std::string& keys) {
  if (keys == BindDefault(flag)) {
    settings_.binds.erase(flag);
  } else {
    settings_.binds[flag] = keys;
  }
  SetIfUnset(flag, keys);
  SaveSettings();
}

void LauncherDialog::SaveSettings() {
  if (!settings_.Save(settings_path_)) {
    REXLOG_WARN("launcher: cannot write {}", settings_path_.string());
  }
  std::error_code ec;
  settings_saved_time_ = std::filesystem::last_write_time(settings_path_, ec);
}

// This executable with its arguments, --launcher=false instead of any
// --launcher flag, and its own log file when one was given (both processes
// would write the same file otherwise): run.log -> run-game.log.
bool LauncherDialog::GameProcess::Start(std::string* error) {
  std::vector<std::string> args = platform::ExeArgs();
  if (args.empty()) args.push_back("asura_wrath");
  auto game_log = [](std::string path) {
    std::filesystem::path p(path);
    return (p.parent_path() / (p.stem().string() + "-game" + p.extension().string())).string();
  };
  std::vector<std::string> game_args = {args[0]};
  bool have_log_file = false;
  log_file.clear();
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--log_file" || a.rfind("--log_file=", 0) == 0) have_log_file = true;
    if (a == "--launcher" || a.rfind("--launcher=", 0) == 0) {
      // "--launcher false" (a separate value) as well.
      if (a == "--launcher" && i + 1 < args.size() && args[i + 1].rfind("-", 0) != 0) ++i;
      continue;
    }
    if (a.rfind("--log_file=", 0) == 0) {
      log_file = game_log(a.substr(11));
      game_args.push_back("--log_file=" + log_file.string());
    } else if (a == "--log_file" && i + 1 < args.size()) {
      game_args.push_back(a);
      log_file = game_log(args[++i]);
      game_args.push_back(log_file.string());
    } else {
      game_args.push_back(a);
    }
  }
  // Otherwise next to this process's numbered log, under the same number
  // (asura_wrath_recomp_072.log -> asura_wrath_recomp_072.game.log), so the
  // SDK prunes both together and the next launcher run takes the next number.
  if (!have_log_file && !LogFile().empty()) {
    const std::filesystem::path& own = LogFile();
    std::error_code ec;
    std::filesystem::create_directories(LogDirectory(), ec);
    log_file = LogDirectory() / (own.stem().string() + ".game.log");
    game_args.push_back("--log_file=" + log_file.string());
  }
  game_args.push_back("--launcher=false");
  if (const auto traces = TraceDirectory(); !traces.empty()) {
    platform::SetEnv("MANTRA_TRACE_DIR", traces.string().c_str());
  }
  // The game applies Render resolution and Texture resolution itself (from
  // launcher.cfg); only values from the shell are passed on.
  if (!RenderScaleFromEnvironment()) platform::SetEnv("MANTRA_RENDER_SCALE", nullptr);
  if (!TextureResolutionFromEnvironment()) platform::SetEnv("MANTRA_TEXTURE_RESOLUTION", nullptr);
  if (std::string why; !process.Start(platform::ExePath(), game_args, false, &why)) {
    *error = std::string(T("Could not start the game: ")) + why;
    return false;
  }
  REXLOG_INFO("launcher: started the game (pid {})", process.Id());
  stopping = false;
  return true;
}

void LauncherDialog::GameProcess::Stop() {
  if (!process.Running() || stopping) return;
  process.Terminate();
  stopping = true;
  stop_time = std::chrono::steady_clock::now();
}

bool LauncherDialog::GameProcess::Poll(bool* failed) {
  *failed = false;
  if (!process.Running()) return false;
  const std::optional<platform::ExitStatus> status = process.TryWait();
  if (!status) {
    if (stopping && std::chrono::steady_clock::now() - stop_time > std::chrono::seconds(5)) {
      process.Kill();
    }
    return true;
  }
  *failed = !stopping && !status->Ok();
  exit_text = fmt::format("{} {}", status->normal ? "status" : "signal", status->code);
  REXLOG_INFO("launcher: the game exited ({} {})", status->normal ? "status" : "signal",
              status->code);
  stopping = false;
  return false;
}

void LauncherDialog::UseDroppedPath(const std::filesystem::path& path) {
  std::error_code ec;
  // A save: its file, or any folder while Game data > Saves shows.
  if ((page_ == Page::kSaves && saves_tab_shown_ == kSavesInfo &&
       !std::filesystem::is_regular_file(path / "default.xex", ec)) ||
      (std::filesystem::is_regular_file(path, ec) && !FindSaveFile(path).empty())) {
    ImportSaveFrom(path);
    return;
  }
  page_ = Page::kSaves;
  saves_tab_request_ = kSavesFolders;
  if (path.filename() == "default.xex") {
    UseDroppedPath(path.parent_path());
    return;
  }
  if (IsShaderCacheFile(path)) {
    saves_tab_request_ = kSavesShaders;
    ImportShaderCache(path);
    return;
  }
  // Add-on packages, or a folder of them (not the game's or the Files folder).
  if (!std::filesystem::is_regular_file(path / "default.xex", ec) &&
      !std::filesystem::equivalent(path, platform::FilesDir(), ec) && InstallDlc(path)) {
    return;
  }
  if (std::filesystem::is_directory(path, ec)) {
    if (std::filesystem::is_regular_file(path / "default.xex", ec)) {
      iso_path_.clear();
      SetGameData(path.string());
    } else {
      // Not the game: the folder for the game's files.
      SetFilesFolder(path);
      message_ = T("That folder has no default.xex, so it is now the folder for the game's "
                   "files (Game data > Folders).");
    }
    return;
  }
  if (IsDiscImage(path) || std::filesystem::is_regular_file(path, ec)) {
    if (iso_extract_.state == IsoExtract::kRunning) return;
    iso_path_ = path;
    // Default: in the Files folder when one was chosen, else a folder next
    // to the image, or the user data folder if that one is read-only.
    std::filesystem::path target = path.parent_path() / path.stem();
    if (!settings_.data_folder.empty()) {
      target = std::filesystem::path(settings_.data_folder) / path.stem();
    } else if (!platform::IsWritable(path.parent_path())) {
      target = platform::FilesDir() / "game";
    }
    std::snprintf(iso_target_buffer_, sizeof(iso_target_buffer_), "%s", target.string().c_str());
    iso_extract_.state = IsoExtract::kIdle;
    message_.clear();
  }
}

void LauncherDialog::OnFileDrop(rex::ui::FileDropEvent& e) {
  if (!playing_) UseDroppedPath(e.filename());
}

void LauncherDialog::SelectPage(Page page) {
  page_ = page;
  capture_flag_.clear();
  pad_capture_ = -1;
  if (page_ != Page::kControls) ClosePad();
  confirm_.clear();
  if (page_ == Page::kSaves) saves_scanned_ = false;
}

// FeedGamepadNav's button bits past SDL's buttons: the triggers.
constexpr int kNavLeftTrigger = 30, kNavRightTrigger = 31;

void LauncherDialog::FeedGamepadNav(ImGuiIO& io) {
  if (!nav_subsystem_ && !SDL_WasInit(SDL_INIT_GAMEPAD)) {
    nav_subsystem_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
  }
  // Every connected controller (the game's SDL driver opened some already).
  int count = 0;
  uint32_t buttons = 0;
  float lx = 0, ly = 0, rx = 0, ry = 0;
  if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
    for (int i = 0; i < count; ++i) {
      SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
      if (!pad && (pad = SDL_OpenGamepad(ids[i]))) nav_pads_.push_back(pad);
      if (!pad) continue;
      for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && b < kNavLeftTrigger; ++b) {
        if (SDL_GetGamepadButton(pad, SDL_GamepadButton(b))) buttons |= 1u << b;
      }
      // The triggers, as buttons (past half way).
      if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16384) buttons |= 1u << kNavLeftTrigger;
      if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16384) buttons |= 1u << kNavRightTrigger;
      const float x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0f;
      const float y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0f;
      if (x * x + y * y > lx * lx + ly * ly) lx = x, ly = y;
      const float x2 = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX) / 32767.0f;
      const float y2 = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) / 32767.0f;
      if (x2 * x2 + y2 * y2 > rx * rx + ry * ry) rx = x2, ry = y2;
    }
    SDL_free(ids);
  }
  // Controls > Test and Setup listen to the controller themselves (every
  // button), as does binding one: nothing goes to the navigation, but B (or
  // Circle) held for a second goes back to the Controller tab, which navigates.
  // The game Play started (its own window) has the controller while it has
  // the focus; back here (Alt+Tab) the menu has it again (SDL leaves an
  // unfocused window's controller alone).
  // The test takes it only once started from its button: landing on the tab
  // leaves the controller to the menu.
  if (page_ != Page::kControls || controls_tab_ != 0) pad_test_dialog_ = pad_test_on_ = false;
  const bool listening = page_ == Page::kControls &&
                         ((controls_tab_ == 0 && pad_test_on_) ||
                          (controls_tab_ == 3 && setup_ && setup_->Busy())) &&
                         pad_capture_ < 0;
  const auto now = std::chrono::steady_clock::now();
  if (listening && (buttons >> SDL_GAMEPAD_BUTTON_EAST) & 1) {
    if (nav_back_since_ == std::chrono::steady_clock::time_point{}) nav_back_since_ = now;
    if (now - nav_back_since_ > std::chrono::milliseconds(1000)) {
      // The test stops (its dialog stays open); Setup stops listening.
      if (controls_tab_ == 0) {
        pad_test_on_ = false;
      } else {
        setup_->Back();
      }
      nav_wait_release_ = true;
      nav_back_since_ = {};
    }
  } else {
    nav_back_since_ = {};
  }
  if (nav_wait_release_ && !buttons) nav_wait_release_ = false;
  const bool game_has_pad = game_.Running() && !(window_ && window_->HasFocus());
  if (listening || nav_wait_release_ || pad_capture_ >= 0 || game_has_pad) {
    nav_held_ = buttons;  // pressed before: not a press once navigation is back
    nav_blocked_ = buttons;
    buttons = 0, lx = ly = rx = ry = 0;
  } else {
    // A button still held from then (the A just bound in Setup) reaches the
    // menu only once let go and pressed again: else its release clicks what
    // the cursor is on (Setup's Set, listening again).
    nav_blocked_ &= buttons;
    buttons &= ~nav_blocked_;
  }
  // The navigation chosen in Controls > Controller (launcher_nav.h).
  if (!nav_) nav_ = std::make_unique<ControllerNav>();
  if (!cursor_art_loaded_ && !asset_job_.running) {
    cursor_art_ = LoadImage(ChapterArtDir() / "cursor_game.rgba");
    cursor_art_loaded_ = true;
    nav_look_.clear();
  }
  if (nav_look_ != settings_.pad_cursor) {
    nav_->SetLook(MakeCursorLook(
        settings_.pad_cursor, reinterpret_cast<ImTextureID>(cursor_art_.texture.get())));
    nav_look_ = settings_.pad_cursor;
  }
  nav_->SetSpeed(0.5f * float(settings_.pad_cursor_speed) / 100.0f);
  nav_->SetSize(float(settings_.pad_cursor_size) / 100.0f);
  NavInput in;
  in.buttons = buttons;
  in.lx = lx, in.ly = ly, in.rx = rx, in.ry = ry;
  if (nav_->Feed(io, in)) last_input_ = std::chrono::steady_clock::now();
  if (count == 0) io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
  const uint32_t pressed = buttons & ~nav_held_;
  nav_held_ = buttons;
  if (pressed) last_input_ = std::chrono::steady_clock::now();
  // A page just entered with LT / RT: its first tab.
  if (enter_tab_edge_ && page_tabs_of_ == page_) {
    if (!page_tabs_.empty()) NavTab(page_tabs_.front());
    enter_tab_edge_ = 0;
  }
  // LB / RB: the previous / next tab of this page, stopping at its first and
  // last; LT / RT: the previous / next page (as the sidebar lists them),
  // stopping at the first and last too. Either puts the cursor on the new
  // tab's or page's first item (focus_panel_).
  const auto& pages_list = Pages();
  const int pages = int(pages_list.size());
  const int tab_step = ((pressed >> SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) & 1) -
                       ((pressed >> SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) & 1);
  const int page_step = ((pressed >> kNavRightTrigger) & 1) - ((pressed >> kNavLeftTrigger) & 1);
  if ((tab_step || page_step) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
    if (tab_step && page_tabs_of_ == page_) {
      const auto shown = std::find(page_tabs_.begin(), page_tabs_.end(), page_tab_shown_);
      if (shown != page_tabs_.end()) {
        const int at_tab = int(shown - page_tabs_.begin());
        const int next_tab = std::clamp(at_tab + tab_step, 0, int(page_tabs_.size()) - 1);
        if (next_tab != at_tab) {
          NavTab(page_tabs_[next_tab]);
          focus_panel_ = false;  // the cursor stays where it is
        }
      }
    }
    if (page_step) {
      int at = 0;
      while (at < pages && pages_list[at]->Id() != page_) ++at;
      const int next = std::clamp(at + page_step, 0, pages - 1);
      if (next != at) {
        SelectPage(pages_list[next]->Id());
        enter_tab_edge_ = 1;
        focus_panel_ = false;  // the cursor stays where it is
      }
    }
  }
  // B (or Start) with nothing for ImGui to close: the launcher's Back (in
  // game, resume; with Quit's or Restart's confirmation open, Cancel).
  const bool back = (pressed >> SDL_GAMEPAD_BUTTON_EAST) & 1 || (pressed >> SDL_GAMEPAD_BUTTON_START) & 1;
  const bool other_popup =
      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !quit_confirm_ && !restart_confirm_;
  if (back && !other_popup && !ImGui::IsAnyItemActive()) Back();
}

void LauncherDialog::NavTab(int id) { CurrentPage().RequestTab(*this, id); }

// The launcher's pages: each its own LauncherPage, drawn by its LauncherDialog
// member and keeping its tab request in another.
class LauncherDialog::DialogPage final : public LauncherPage {
 public:
  constexpr DialogPage(Page id, const char* title, void (LauncherDialog::*draw)(float),
                       int LauncherDialog::*tab_request)
      : id_(id), title_(title), draw_(draw), tab_request_(tab_request) {}
  Page Id() const override { return id_; }
  const char* Title() const override { return title_; }
  bool Tabbed() const override { return tab_request_ != nullptr; }
  void Draw(LauncherDialog& dialog, float scale) const override { (dialog.*draw_)(scale); }
  void RequestTab(LauncherDialog& dialog, int tab) const override {
    if (tab_request_) dialog.*tab_request_ = tab;
  }

 private:
  Page id_;
  const char* title_;
  void (LauncherDialog::*draw_)(float);
  int LauncherDialog::*tab_request_;  // null: no tabs
};

const std::vector<const LauncherDialog::LauncherPage*>& LauncherDialog::Pages() {
  static const DialogPage kSaves(Page::kSaves, "Game data", &LauncherDialog::DrawSaves,
                                 &LauncherDialog::saves_tab_request_);
  static const DialogPage kControls(Page::kControls, "Controls", &LauncherDialog::DrawControls,
                                    &LauncherDialog::controls_tab_request_);
  static const DialogPage kAchievements(Page::kAchievements, "Achievements",
                                        &LauncherDialog::DrawAchievements, nullptr);
  static const DialogPage kSettings(Page::kSettings, "Settings", &LauncherDialog::DrawSettings,
                                    &LauncherDialog::settings_tab_request_);
  static const DialogPage kReport(Page::kReport, "Report an issue", &LauncherDialog::DrawReport,
                                  &LauncherDialog::report_tab_request_);
  static const DialogPage kAbout(Page::kAbout, "About", &LauncherDialog::DrawAbout, nullptr);
  static const std::vector<const LauncherPage*> pages = {&kSaves,    &kControls, &kAchievements,
                                                         &kSettings, &kReport,   &kAbout};
  return pages;
}

const LauncherDialog::LauncherPage& LauncherDialog::CurrentPage() const {
  for (const LauncherPage* page : Pages()) {
    if (page->Id() == page_) return *page;
  }
  return *Pages().front();
}

// With focus_panel_ set: the cursor goes to the first item drawn after this
// (SetKeyboardFocusHere without activating it: a text field isn't opened for
// typing, and the cursor shows).
void LauncherDialog::FocusPanelHere() {
  if (!focus_panel_) return;
  focus_panel_ = false;
  ImGui::SetNavWindow(ImGui::GetCurrentContext()->CurrentWindow);
  ImGui::NavMoveRequestSubmit(ImGuiDir_None, ImGuiDir_Down,
                              ImGuiNavMoveFlags_IsTabbing | ImGuiNavMoveFlags_FocusApi,
                              ImGuiScrollFlags_KeepVisibleEdgeX | ImGuiScrollFlags_KeepVisibleEdgeY);
  ImGuiContext& g = *ImGui::GetCurrentContext();
  g.NavTabbingDir = 1;
  g.NavTabbingCounter = 1;
}

void LauncherDialog::Back() {
  if (playing_) return;
  last_input_ = std::chrono::steady_clock::now();
  if (setup_ && setup_->Back()) {
  } else if (pad_capture_ >= 0) {
    pad_capture_ = -1;
  } else if (!capture_flag_.empty()) {
    capture_flag_.clear();
  } else if (drawer_open_) {
    drawer_open_ = false;
  } else if (in_game_needs_restart_) {
    // An open confirmation takes it (Cancel), else the launcher resumes.
    resume_requested_ = true;
  }
}

void LauncherDialog::OnKeyDown(rex::ui::KeyEvent& e) {
  if (playing_) return;
  last_input_ = std::chrono::steady_clock::now();
  if (pad_capture_ >= 0) {
    e.set_handled(true);
    if (e.virtual_key() == rex::ui::VirtualKey::kEscape) pad_capture_ = -1;
    return;
  }
  // Controls > Setup listening: Escape stops it.
  if (setup_ && setup_->Listening()) {
    e.set_handled(true);
    if (e.virtual_key() == rex::ui::VirtualKey::kEscape) setup_->Back();
    return;
  }
  if (capture_flag_.empty()) return;
  e.set_handled(true);
  const rex::ui::VirtualKey vk = e.virtual_key();
  if (vk == rex::ui::VirtualKey::kEscape) {
    capture_flag_.clear();
    return;
  }
  // Modifiers alone can't be bound (the SDK reads them as part of a combo);
  // wait for the key they go with.
  if (IsModifierKey(vk)) return;
  const std::string name = rex::ui::VirtualKeyToString(vk);
  if (name.empty()) return;
  if (IsOverlayBind(capture_flag_)) {
    SetBind(capture_flag_, name);
    capture_flag_.clear();
    return;
  }
  std::string token;
  if (e.is_shift_pressed()) token += "Shift+";
  if (e.is_ctrl_pressed()) token += "Ctrl+";
  if (e.is_alt_pressed()) token += "Alt+";
  token += name;
  auto keys = SplitKeys(FlagValue(capture_flag_));
  keys.resize(std::max<size_t>(keys.size(), 2));
  keys[capture_slot_] = token;
  // The other slot keeps its key unless it is now the same.
  if (keys[1 - capture_slot_] == token) keys[1 - capture_slot_].clear();
  SetBind(capture_flag_, JoinKeys(keys));
  capture_flag_.clear();
}

void LauncherDialog::LimitFrameRate(ImGuiIO& io) {
  // Over the game the window paints at the game's rate anyway, and a sleep
  // here would hold back the game's frames too (the FPS counter, which
  // counts the game's own frames, wouldn't show it).
  if (OverGame()) return;
  using clock = std::chrono::steady_clock;
  const auto now = clock::now();
  bool active = io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || io.MouseWheel != 0 ||
                ImGui::IsAnyMouseDown() || !io.InputQueueCharacters.empty() ||
                ImGui::IsAnyItemActive();
  // Things that move on their own: background jobs, the live controller view.
  active |= !capture_flag_.empty() || pad_capture_ >= 0 || page_ == Page::kControls ||
            shader_build_.state == ShaderBuild::kRunning ||
            iso_extract_.state == IsoExtract::kRunning || asset_job_.running;
  active |= drawer_t_ != (drawer_open_ ? 1.0f : 0.0f);  // the drawer slides
  if (active) last_input_ = now;
  // 60 fps in use, 20 fps after 3 s without input (10 fps while the game
  // runs, to leave it the GPU).
  const bool idle = now - last_input_ > std::chrono::seconds(3);
  const auto period =
      std::chrono::microseconds(!idle ? 16667 : game_.Running() ? 100000 : 50000);
  if (last_frame_ != clock::time_point{} && now < last_frame_ + period) {
    std::this_thread::sleep_until(last_frame_ + period);
  }
  last_frame_ = std::max(clock::now(), last_frame_ + period);
}

void LauncherDialog::OnDraw(ImGuiIO& io) {
  if (playing_) return;
  {  // A stuck launcher shows in the log (what it was doing comes before).
    static auto prev = std::chrono::steady_clock::now();
    const auto t = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t - prev).count();
    if (ms > 1000) REXLOG_WARN("launcher: no frame for {} ms", ms);
    prev = t;
  }
  LimitFrameRate(io);
  FeedGamepadNav(io);
  if (nav_) nav_->Draw();
  ApplyPicked();
  // Got going with these settings (an import's guard, see launcher.h).
  if (!started_checked_ && ImGui::GetTime() - started_at_ > 3.0) {
    started_checked_ = true;
    StartedWithSettings(settings_path_);
  }
  if (!dlc_beside_checked_) {
    dlc_beside_checked_ = true;
    if (FreshInstall()) AddDlcBesideLauncher();  // first start only
  }
  if (bool failed; game_.Running() && !game_.Poll(&failed)) {
    // The game may have changed settings (Esc in game), saves and
    // achievements.
    std::error_code ec;
    if (std::filesystem::last_write_time(settings_path_, ec) != settings_saved_time_ && !ec) {
      settings_.Load(settings_path_);
      std::snprintf(game_data_buffer_, sizeof(game_data_buffer_), "%s",
                    settings_.game_data.c_str());
      SetLauncherLanguage(settings_.language);
      settings_saved_time_ = std::filesystem::last_write_time(settings_path_, ec);
    }
    saves_scanned_ = false;
    achievements_loaded_ = false;
    if (failed) message_ = T("The game closed with an error (see the log).");
    if (debug_run_state_.active) EndDebugRun(failed);
  }
  shader_build_.Tick();
  // A restore's follow-up (settings, game folder) whatever page is shown: it
  // may end with Settings > Backup closed.
  if (backup_job_.restoring && !backup_job_.handled &&
      (backup_job_.state == BackupJob::kDone || backup_job_.state == BackupJob::kFailed)) {
    FinishBackupRestore();
  }
  if (iso_extract_.state == IsoExtract::kDone) {
    if (iso_extract_.worker.joinable()) iso_extract_.worker.join();
    iso_extract_.state = IsoExtract::kIdle;
    iso_path_.clear();
    SetGameData(iso_extract_.out.string());
  }
  if (asset_job_.finished) {
    asset_job_.Join();
    achievements_loaded_ = false;
    chapter_art_loaded_ = false;
    cursor_art_loaded_ = false;
    bool failed;
    {
      std::lock_guard<std::mutex> lock(asset_job_.mutex);
      failed = !asset_job_.error.empty();
    }
    if (!failed) StartAssetJob();  // the language may have changed meanwhile
  }
  const ImVec2 display = io.DisplaySize;
  // Portrait or near-square windows (phones, narrow desktop windows): the
  // sidebar would squeeze the panel, so it becomes a drawer, and the layout
  // scales for a 720x1280 portrait screen instead of 1280x720.
  const bool compact = display.x < display.y * 1.25f;
  // Fitting the layout to the screen keeps text readable on monitors; on a
  // phone (a small screen with dense pixels) it would be tiny, so the text
  // keeps a size in the display's own units (Android dp) at least, and the
  // pages scroll instead.
  const float density = window_ ? float(window_->GetDpi()) / float(window_->GetMediumDpi()) : 1.0f;
  const float fit =
      compact ? std::min(display.x / 720.0f, display.y / 1280.0f)
              : std::min(display.y / 720.0f, display.x / 1280.0f);
  // Then the launcher's zoom (the − / + under the logo).
  const float scale = std::clamp(std::max(fit, 0.85f * density), 0.6f, 4.0f) *
                      float(settings_.ui_zoom) / 100.0f;
  UsePalette(OverGame(), LauncherThemeFor(settings_.theme));

  ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
  ImGui::SetNextWindowSize(display, ImGuiCond_Always);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, kBackground);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoBringToFrontOnFocus;
  // Wide: the sidebar is always shown. A drawer opened by default only
  // takes effect when the first frame is narrow.
  if (!compact) {
    drawer_open_ = false, drawer_t_ = 0.0f;
  } else if (std::exchange(first_layout_, false) && drawer_open_) {
    drawer_t_ = 1.0f;  // shown at once, not sliding in
  }
  first_layout_ = false;
  if (ImGui::Begin("##asura_launcher", nullptr, flags)) {
    if (compact) {
      // The panel has the window; the menu button sits in its top band,
      // level with the page title.
      const float button = 44.0f * scale, margin = 12.0f * scale;
      const float band = DrawPanel(ImVec2(0, 0), display, scale, margin * 2 + button);
      if (MenuButton(ImVec2(margin, std::floor((band - button) * 0.5f)), button, scale)) {
        drawer_open_ = !drawer_open_;
      }
    } else {
      // The launcher has the window to itself: sidebar left, panel right.
      const float sidebar_w = std::floor(std::max(display.x * 0.25f, 240.0f * scale));
      DrawSidebar(ImVec2(0, 0), ImVec2(sidebar_w, display.y), scale);
      DrawPanel(ImVec2(sidebar_w, 0), ImVec2(display.x - sidebar_w, display.y), scale);
    }
    // Achievements > Reset achievements...: its confirmation.
    if (std::exchange(reset_achievements_request_, false)) ImGui::OpenPopup("##reset_achievements");
    if (DrawResetAchievementsConfirm(scale)) {
      std::string failed;
      // The launcher's record, emptied (not removed: it would start over
      // from the game's own, which stay).
      for (const auto& path : ShownAchievementFiles()) {
        const auto own = LauncherAchievementFile(path);
        if (!WriteUnlocks(own, {})) failed = own.string();
      }
      message_ = failed.empty() ? T("The achievements were reset.")
                                : T("Could not reset the achievements: ") + failed;
      achievements_loaded_ = false;
    }
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
  if (compact) DrawCompact(display, scale);
}

// The ☰ button: three bars, with a dot when the sidebar has a notice.
bool LauncherDialog::MenuButton(const ImVec2& at, float size, float scale) {
  ImGui::SetCursorScreenPos(at);
  const bool clicked = ImGui::InvisibleButton("##menu", ImVec2(size, size));
  const bool hovered = ImGui::IsItemHovered();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  if (hovered || drawer_open_) {
    draw->AddRectFilled(at, ImVec2(at.x + size, at.y + size), IM_COL32(255, 255, 255, 24),
                        4.0f * scale);
  }
  const float w = size * 0.56f, h = std::max(2.0f, std::round(size * 0.07f));
  const float x = at.x + (size - w) * 0.5f;
  for (int i = -1; i <= 1; ++i) {
    const float y = std::round(at.y + size * 0.5f + i * size * 0.2f - h * 0.5f);
    draw->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), U32(kPanelText), h * 0.5f);
  }
  if (sidebar_notice_) {
    draw->AddCircleFilled(ImVec2(at.x + size * 0.82f, at.y + size * 0.2f), size * 0.1f,
                          U32(ImVec4(0.95f, 0.55f, 0.40f, 1.0f)));
  }
  return clicked;
}

// The sidebar as a drawer, in a window of its own above the panel. It is drawn
// every frame, off screen when closed: Play/Resume and Esc live in it.
void LauncherDialog::DrawCompact(const ImVec2& display, float scale) {
  const ImGuiIO& io = ImGui::GetIO();
  const float target = drawer_open_ ? 1.0f : 0.0f;
  const float step = std::min(io.DeltaTime * 8.0f, 1.0f);
  drawer_t_ = drawer_t_ < target ? std::min(target, drawer_t_ + step)
                                 : std::max(target, drawer_t_ - step);
  const float ease = 1.0f - (1.0f - drawer_t_) * (1.0f - drawer_t_);
  // The whole screen: the drawer is the home screen (Play or Resume first).
  const float w = std::floor(display.x);
  const bool shown = drawer_t_ > 0.0f;
  // Closed: only the sidebar's own rectangle, just left of the screen.
  ImGui::SetNextWindowPos(shown ? ImVec2(0, 0) : ImVec2(-w, 0), ImGuiCond_Always);
  ImGui::SetNextWindowSize(shown ? display : ImVec2(w, display.y), ImGuiCond_Always);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoBackground;
  if (ImGui::Begin("##asura_drawer", nullptr, flags)) {
    const float x = shown ? -w * (1.0f - ease) : -w;
    if (shown) {
      // Dim the panel; a click or tap beside the drawer closes it.
      ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(0, 0), display,
                                                IM_COL32(0, 0, 0, int(140 * ease)));
      if (drawer_open_ && ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0) &&
          io.MousePos.x > x + w && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        drawer_open_ = false;
      }
    }
    const Page before = page_;
    DrawSidebar(ImVec2(x, 0), ImVec2(w, display.y), scale);
    if (page_ != before) drawer_open_ = false;  // a page was picked (or a notice sent there)
  }
  ImGui::End();
  ImGui::PopStyleVar(3);
}

// The game's Japanese title font only has the kanji of the game's own
// titles: Japanese headings use the text font, which has the rest.
ImFont* LauncherDialog::HeadingFont() const {
  return LauncherLanguage() == 2 ? font_ : title_font_;
}

bool LauncherDialog::SidebarButton(const char* label, bool selected, float width, float height) {
  if (button_.texture && !kLightSide) {
    // The toast's band, scaled to the button's height and repeated along it
    // (it loops horizontally); warm when selected, brighter when hovered.
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 to(at.x + width, at.y + height);
    const bool hovered = ImGui::IsMouseHoveringRect(at, to) && ImGui::IsWindowHovered();
    const float repeat = width / (button_.width * height / std::max(button_.height, 1.0f));
    const ImVec4 tint = selected  ? ImVec4(1.00f, 0.78f, 0.60f, 1.0f)
                        : hovered ? ImVec4(1.00f, 1.00f, 1.00f, 1.0f)
                                  : ImVec4(0.80f, 0.80f, 0.80f, 1.0f);
    ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(button_.texture.get()), at,
                                         to, ImVec2(0, 0), ImVec2(repeat, 1), U32(tint));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? kButtonSelected : kButton);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? kButtonSelected : kButtonHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kButtonSelected);
    ImGui::PushStyleColor(ImGuiCol_Border, kSideBorder);
  }
  // Light text with a shadow-like weight: readable on the dark band (the
  // side's own on a light side).
  ImGui::PushStyleColor(ImGuiCol_Text, kLightSide ? kSideText
                                       : selected ? ImVec4(1.0f, 0.93f, 0.84f, 1.0f)
                                                  : ImVec4(0.92f, 0.90f, 0.86f, 1.0f));
  const bool clicked = ImGui::Button(label, ImVec2(width, height));
  ImGui::PopStyleColor(5);
  return clicked;
}

// In game: Restart and Quit, above Resume, after a confirmation (Esc or Cancel
// goes back).
void LauncherDialog::DrawQuit(float scale) {
  ImGui::PushFont(font_, 24.0f * scale);
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.06f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.12f));
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.73f, 0.70f, 1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(16 * scale, 8 * scale));
  {
    // Top right of the window, out of the way of Resume.
    const std::string text = std::string(T("Quit the game")) + "##quit";
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 button_size(ImGui::CalcTextSize(text.c_str(), nullptr, true).x + 32 * scale,
                             ImGui::GetFontSize() + 16 * scale);
    ImGui::SetCursorScreenPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - button_size.x - 24 * scale,
               viewport->WorkPos.y + 20 * scale));
    if (ImGui::Button(text.c_str(), button_size)) ImGui::OpenPopup("##quit_confirm");
    // Restart, left of it (asks first, as the Restart a change needs).
    const std::string restart = std::string(T("Restart")) + "##restart_game";
    const ImVec2 restart_size(ImGui::CalcTextSize(restart.c_str(), nullptr, true).x + 32 * scale,
                              button_size.y);
    ImGui::SetCursorScreenPos(ImVec2(
        viewport->WorkPos.x + viewport->WorkSize.x - button_size.x - restart_size.x - 32 * scale,
        viewport->WorkPos.y + 20 * scale));
    if (ImGui::Button(restart.c_str(), restart_size)) ImGui::OpenPopup("##restart_confirm");
  }
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(4);
  ImGui::PopFont();

  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::PushFont(font_, 26.0f * scale);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * scale, 22 * scale));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.11f, 0.10f, 0.10f, 0.98f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.55f));
  quit_confirm_ = ImGui::BeginPopupModal("##quit_confirm", nullptr,
                                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                             ImGuiWindowFlags_AlwaysAutoResize);
  if (quit_confirm_) {
    ImGui::TextUnformatted(T("Quit the game?"));
    HintText("%s", T("Progress since the last save is lost."));
    ImGui::Spacing();
    ImGui::Spacing();
    const float w = 180 * scale;
    if (ImGui::Button(T("Quit"), ImVec2(w, 0))) {
      ImGui::CloseCurrentPopup();
      REXLOG_INFO("launcher: quit from the in-game launcher");
      // As closing the window: the game shuts down the usual way.
      if (window_) window_->RequestClose();
    }
    ImGui::SameLine();
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();  // Enter = Cancel
    // Esc (the launcher's own key, which would resume the game) goes back.
    const bool esc = std::exchange(resume_requested_, false);
    if (ImGui::Button(T("Cancel"), ImVec2(w, 0)) || esc) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar();
  ImGui::PopFont();
}

bool LauncherDialog::DrawRestartConfirm(float scale) {
  bool confirmed = false;
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::PushFont(font_, 26.0f * scale);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * scale, 22 * scale));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.11f, 0.10f, 0.10f, 0.98f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.55f));
  restart_confirm_ = ImGui::BeginPopupModal("##restart_confirm", nullptr,
                                            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                                ImGuiWindowFlags_AlwaysAutoResize);
  if (restart_confirm_) {
    ImGui::TextUnformatted(T("Restart the game?"));
    HintText("%s", T("Progress since the last save is lost."));
    ImGui::Spacing();
    ImGui::Spacing();
    const float w = 180 * scale;
    if (ImGui::Button((std::string(T("Restart")) + "##restart_yes").c_str(), ImVec2(w, 0))) {
      ImGui::CloseCurrentPopup();
      confirmed = true;
    }
    ImGui::SameLine();
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();  // Enter = Cancel
    // Esc (the launcher's own key, which would resume the game) goes back.
    const bool esc = std::exchange(resume_requested_, false);
    if (ImGui::Button((std::string(T("Cancel")) + "##restart_no").c_str(), ImVec2(w, 0)) || esc) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar();
  ImGui::PopFont();
  return confirmed;
}

void LauncherDialog::SetZoom(int percent) {
  percent = std::clamp(percent, 50, 200);
  if (percent == settings_.ui_zoom) return;
  settings_.ui_zoom = percent;
  // Not a change of the game's settings: Cancel (over the game) leaves it.
  opened_settings_.ui_zoom = percent;
  opened_serialized_ = opened_settings_.Serialize();
  SaveSettings();
}

void LauncherDialog::DrawZoom(const ImVec2& at, float width, float height, float scale) {
  ImGui::PushID("##zoom");
  ImGui::PushFont(font_, 18.0f * scale);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_Border, kSideBorder);
  ImGui::PushStyleColor(ImGuiCol_Button, SideTint(0.03f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SideTint(0.10f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, SideTint(0.16f));
  ImGui::PushStyleColor(ImGuiCol_Text, kSideText);
  const float button = height, label_w = 76 * scale;
  const float x = at.x + std::floor((width - (button * 2 + label_w)) * 0.5f);
  const int zoom = settings_.ui_zoom;
  // − and + drawn as Android's icons (ic_zoom_out / ic_zoom_in: 24 units,
  // in the middle 20 of the button's 36), not the font's glyphs.
  auto icon = [&](bool plus) {
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float u = (max.x - min.x) * (20.0f / 36.0f) / 24.0f;
    const ImVec2 o(min.x + (max.x - min.x - 24 * u) * 0.5f, min.y + (max.y - min.y - 24 * u) * 0.5f);
    auto rect = [&](float x0, float y0, float x1, float y1) {
      ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(o.x + x0 * u, o.y + y0 * u),
                                                ImVec2(o.x + x1 * u, o.y + y1 * u),
                                                ImGui::GetColorU32(ImGuiCol_Text));
    };
    rect(5, 11, 19, 13);
    if (plus) rect(11, 5, 13, 19);
  };
  ImGui::SetCursorScreenPos(ImVec2(x, at.y));
  ImGui::BeginDisabled(zoom <= 50);
  if (ImGui::Button("##smaller", ImVec2(button, button))) SetZoom(zoom - 10);
  icon(false);
  ImGui::EndDisabled();
  // The size, as a button that goes back to 100%.
  ImGui::SetCursorScreenPos(ImVec2(x + button, at.y));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
  if (zoom != 100) ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
  const std::string label = std::to_string(zoom) + "%##reset";
  if (ImGui::Button(label.c_str(), ImVec2(label_w, button))) SetZoom(100);
  if (zoom != 100) ImGui::PopStyleColor();
  ImGui::PopStyleColor(2);
  ImGui::SetItemTooltip("%s", T("Launcher size: click for 100%"));
  ImGui::SetCursorScreenPos(ImVec2(x + button + label_w, at.y));
  ImGui::BeginDisabled(zoom >= 200);
  if (ImGui::Button("##larger", ImVec2(button, button))) SetZoom(zoom + 10);
  icon(true);
  ImGui::EndDisabled();
  ImGui::PopStyleColor(5);
  ImGui::PopStyleVar(3);
  ImGui::PopFont();
  ImGui::PopID();
}

void LauncherDialog::DrawSidebar(const ImVec2& pos, const ImVec2& size, float scale) {
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), U32(kSidebar));
  // Subtle shadow on the panel side.
  draw->AddRectFilledMultiColor(ImVec2(pos.x + size.x - 6 * scale, pos.y),
                                ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(0, 0, 0, 0),
                                IM_COL32(0, 0, 0, kLightSide ? 30 : 90), IM_COL32(0, 0, 0, kLightSide ? 30 : 90), IM_COL32(0, 0, 0, 0));

  const float title_size = 30.0f * scale, button_size = 20.0f * scale;

  // Play, at the bottom. In game, after a change: Cancel under it, back to
  // the settings the launcher opened with.
  const std::string serialized = settings_.Serialize();
  const bool can_cancel = OverGame() && serialized != opened_serialized_;
  // Apply changes as they're made: once a slider or field is let go, so a
  // drag doesn't apply every step. Cancel and Resume apply as before.
  if (OverGame() && on_change_ && settings_.live_apply && serialized != live_applied_ &&
      !ImGui::IsAnyItemActive() && capture_flag_.empty() && pad_capture_ < 0) {
    live_applied_ = serialized;
    call_in_ui_thread_deferred_([cb = on_change_, s = settings_] { cb(s); });
  }
  // A change that needs the shaders rebuilt (gone again if it's undone),
  // unless a message or the build itself is already showing.
  std::string notice = message_;
  if (notice.empty() && shader_build_.state != ShaderBuild::kRunning) {
    switch (ShaderCacheFitFor(settings_)) {
      case ShaderCacheFit::kMissing: notice = T("The shaders aren't built yet."); break;
      case ShaderCacheFit::kOutdated:
        notice = T("The new render resolution needs the shaders rebuilt.");
        break;
      case ShaderCacheFit::kReady: break;
    }
    if (!notice.empty()) notice += std::string(" ") + T("Game data > Shaders");
  }
  const float notice_wrap = size.x - 20 * scale;
  ImVec2 notice_size(0, 0);
  if (!notice.empty()) {
    ImGui::PushFont(font_, 20.0f * scale);
    notice_size = ImGui::CalcTextSize(notice.c_str(), nullptr, false, notice_wrap);
    ImGui::PopFont();
  }
  // Debug run, under Play: for a game started from here (not over one, not
  // where the game runs in this process).
  const bool show_debug_run = !OverGame() && !play_here_;
  const float play_above = (can_cancel ? 160 : show_debug_run ? 136 : 100) * scale;
  // The menu ends above the notice (or Play). A short window: the gaps
  // shrink first, then the logo, so nothing overlaps.
  const float menu_bottom = pos.y + size.y - play_above - notice_size.y - 10 * scale;
  const float button_h = 34 * scale;
  float gap = 16 * scale, sub_gap = 36 * scale, logo_max = 130 * scale;
  // The zoom row, between the subtitle and the menu.
  const float zoom_h = 26 * scale, zoom_gap = 12 * scale;
  {
    const float menu_h = 6 * button_h + 5 * gap + zoom_gap + zoom_h;
    // Where the logo starts (lower over the title art), its gap and the subtitle.
    const float top = title_.texture ? std::floor(size.x * 0.72f) * 0.62f : 28 * scale;
    const float head = top + 4 * scale + 16 * scale + 16 * scale;  // the subtitle, the version
    float spare = menu_bottom - pos.y - head - sub_gap - menu_h - logo_max;
    if (spare < 0) {
      const float take = std::min(-spare, (16 * scale - 6 * scale) * 5 + (36 * scale - 14 * scale));
      const float gaps_share = take * (50.0f / 72.0f);
      gap -= gaps_share / 5;
      sub_gap -= take - gaps_share;
      spare += take;
    }
    if (spare < 0) logo_max = std::max(40 * scale, logo_max + spare);
  }
  // Logo (art if present, else the title in the game's font), over the title
  // art when there is some.
  float y = pos.y + 28 * scale;
  if (title_.texture) {
    // The art's middle band, as wide as the sidebar, fading into it.
    const float w = size.x;
    const float h = std::floor(w * 0.72f);
    const float aspect = h / w * title_.width / std::max(title_.height, 1.0f);
    const float v0 = std::max(0.0f, 0.42f - aspect * 0.5f), v1 = std::min(1.0f, v0 + aspect);
    draw->AddImage(reinterpret_cast<ImTextureID>(title_.texture.get()), pos,
                   ImVec2(pos.x + w, pos.y + h), ImVec2(0, v0), ImVec2(1, v1));
    const ImU32 clear = U32(ImVec4(kSidebar.x, kSidebar.y, kSidebar.z, 0.0f)), solid = U32(kSidebar);
    draw->AddRectFilledMultiColor(ImVec2(pos.x, pos.y + h * 0.35f), ImVec2(pos.x + w, pos.y + h),
                                  clear, clear, solid, solid);
    y = pos.y + h * 0.62f;
  }
  // The build's version (About's), small, under the subtitle. Its height.
  auto draw_version = [&](float at_y) {
    const std::string& version = GetBuildInfo().version;
    const float vs = 12.0f * scale;
    ImFont* font = font_ ? font_ : ImGui::GetFont();
    const ImVec2 ts = font->CalcTextSizeA(vs, size.x - 20 * scale, 0, version.c_str());
    draw->AddText(font, vs, ImVec2(pos.x + std::max(10 * scale, (size.x - ts.x) * 0.5f), at_y),
                  U32(kSideTextDim), version.c_str());
    return ts.y;
  };
  // In the launcher's font (the game's, else Noto), spaced out like a caption.
  const char* sub = "R E C O M P I L E D";
  const float sub_size = 14.0f * scale;
  ImFont* sub_font = font_ ? font_ : ImGui::GetFont();
  if (logo_.texture) {
    // The visible part of the logo, as wide as the sidebar allows.
    const float vis_w = (logo_.uv1.x - logo_.uv0.x) * logo_.width;
    const float vis_h = (logo_.uv1.y - logo_.uv0.y) * logo_.height;
    const float w = size.x - 28 * scale;
    const float h = std::min(w * vis_h / std::max(vis_w, 1.0f), logo_max);
    const float draw_w = h * vis_w / std::max(vis_h, 1.0f);
    const float x = pos.x + (size.x - draw_w) * 0.5f;
    // White ink: the side's text colour on a light side.
    draw->AddImage(reinterpret_cast<ImTextureID>(logo_.texture.get()), ImVec2(x, y),
                   ImVec2(x + draw_w, y + h), logo_.uv0, logo_.uv1,
                   kLightSide ? U32(kSideText) : IM_COL32_WHITE);
    y += h + 4 * scale;
    const ImVec2 ts = sub_font->CalcTextSizeA(sub_size, FLT_MAX, 0, sub);
    draw->AddText(sub_font, sub_size, ImVec2(pos.x + (size.x - ts.x) * 0.5f, y), U32(kAccent),
                  sub);
    y += ts.y + 2 * scale;
    y += draw_version(y) + zoom_gap;
  } else {
    ImFont* font = title_font_ ? title_font_ : ImGui::GetFont();
    for (const char* text : {"ASURA'S", "WRATH"}) {
      const ImVec2 ts = font->CalcTextSizeA(title_size, FLT_MAX, 0, text);
      const ImVec2 at(pos.x + (size.x - ts.x) * 0.5f, y);
      draw->AddText(font, title_size, ImVec2(at.x + 2 * scale, at.y + 2 * scale),
                    IM_COL32(0, 0, 0, 190), text);  // shadow, readable over the art
      draw->AddText(font, title_size, at, IM_COL32(240, 236, 228, 255), text);
      y += ts.y;
    }
    const ImVec2 ts = sub_font->CalcTextSizeA(sub_size, FLT_MAX, 0, sub);
    draw->AddText(sub_font, sub_size, ImVec2(pos.x + (size.x - ts.x) * 0.5f, y + 2 * scale),
                  U32(kAccent), sub);
    y += ts.y + 4 * scale;
    y += draw_version(y) + zoom_gap;
  }
  DrawZoom(ImVec2(pos.x, y), size.x, zoom_h, scale);
  y += zoom_h + sub_gap;

  ImGui::PushFont(font_, button_size);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_Border, kSideBorder);
  struct Item {
    const char* label;
    Page page;
  };
  // The menu, between the logo and the notice/Play: it scrolls when the
  // window is too short for it (Play stays at the bottom).
  ImGui::SetCursorScreenPos(ImVec2(pos.x, y));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * scale);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  // In the launcher's orange (the SDK's style has a redder one).
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.75f));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, kAccent);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, kAccent);
  const bool menu_open = ImGui::BeginChild("##sidebar_menu", ImVec2(size.x, std::max(menu_bottom - y, button_h)),
                                           ImGuiChildFlags_NavFlattened);
  ImGui::PopStyleColor(5);
  ImGui::PopStyleVar(2);
  if (menu_open) {
    const float menu_w = ImGui::GetContentRegionAvail().x;
    bool first_item = true;
    for (const LauncherPage* page : Pages()) {
      const Item item{page->Title(), page->Id()};
      if (!first_item) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + gap - ImGui::GetStyle().ItemSpacing.y);
      first_item = false;
      ImGui::PushID(item.label);
      const bool clicked = SidebarButton(T(item.label), page_ == item.page, menu_w, button_h);
      ImGui::PopID();
      if (clicked) {
        SelectPage(item.page);
        // Chosen with the controller or keyboard: the cursor goes into the page.
        if (ImGui::GetCurrentContext()->NavCursorVisible) focus_panel_ = true;
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  ImGui::PopFont();

  bool busy = shader_build_.state == ShaderBuild::kRunning ||
              iso_extract_.state == IsoExtract::kRunning;
  sidebar_notice_ = !notice.empty();
  if (!notice.empty()) {
    // In the launcher's font (ImGui's own has no Japanese).
    ImGui::PushFont(font_, 20.0f * scale);
    const float wrap = notice_wrap;
    const ImVec2 text_size = notice_size;
    // Above Play (and Cancel under it).
    const ImVec2 at(pos.x + 10 * scale, pos.y + size.y - play_above - text_size.y);
    // Each wrapped line centred.
    {
      ImFont* font = ImGui::GetFont();
      const float fs = ImGui::GetFontSize();
      const char* text = notice.c_str();
      const char* end = text + notice.size();
      float line_y = at.y;
      while (text < end) {
        const char* cut = font->CalcWordWrapPosition(fs, text, end, wrap);
        if (cut == text) cut = text + 1;
        const char* line_end = cut;
        while (line_end > text && (line_end[-1] == ' ' || line_end[-1] == '\n')) --line_end;
        const ImVec2 ls = font->CalcTextSizeA(fs, FLT_MAX, 0, text, line_end);
        draw->AddText(font, fs, ImVec2(pos.x + (size.x - ls.x) * 0.5f, line_y),
                      U32(kSideNotice), text, line_end);
        line_y += ImGui::GetTextLineHeight();
        text = cut;
        while (text < end && (*text == ' ' || *text == '\n')) ++text;
      }
    }
    if (message_.empty()) {
      // Click to open the Shaders tab.
      ImGui::SetCursorScreenPos(at);
      if (ImGui::InvisibleButton("##notice", ImVec2(wrap, text_size.y))) {
        page_ = Page::kSaves;
        saves_tab_request_ = kSavesShaders;
      }
      if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::PopFont();
  }
  // Over the running game: Resume, or Restart for changes that need one.
  const bool in_game = bool(in_game_needs_restart_);
  if (in_game) DrawQuit(scale);
  ImGui::PushFont(font_, 34.0f * scale);
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SideTint(0.06f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, SideTint(0.12f));
  ImGui::PushStyleColor(ImGuiCol_Text, busy ? ImVec4(0.5f, 0.5f, 0.5f, 1.0f)
                                       : kLightSide ? kSideText
                                                    : ImVec4(0.96f, 0.95f, 0.92f, 1.0f));
  ImGui::SetCursorScreenPos(
      ImVec2(pos.x, pos.y + size.y - (can_cancel ? 150 : show_debug_run ? 126 : 90) * scale));
  const bool restart = in_game && in_game_needs_restart_(settings_);
  // The game started from here: Stop while it runs.
  const bool stop = !in_game && game_.Running();
  if (stop) busy = false;  // the jobs wait for the game instead
  const char* play_label = stop       ? T("Stop")
                           : !in_game ? T("Play")
                           : restart  ? T("Restart")
                                      : T("Resume");
  // The label after an icon: a triangle (Play, Resume, Restart), a square (Stop).
  const bool clicked = ImGui::Button("##play", ImVec2(size.x, 64 * scale));
  const bool play_hovered = ImGui::IsItemHovered();
  {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const ImVec2 ts = ImGui::CalcTextSize(play_label);
    const float icon = ImGui::GetFontSize() * 0.5f, gap_x = 12 * scale;
    const float x = a.x + (b.x - a.x - icon - gap_x - ts.x) * 0.5f, cy = (a.y + b.y) * 0.5f;
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
    if (stop) {
      draw->AddRectFilled(ImVec2(x, cy - icon * 0.5f), ImVec2(x + icon, cy + icon * 0.5f), col);
    } else {
      draw->AddTriangleFilled(ImVec2(x, cy - icon * 0.62f), ImVec2(x, cy + icon * 0.62f),
                              ImVec2(x + icon, cy), col);
    }
    draw->AddText(ImVec2(x + icon + gap_x, cy - ts.y * 0.5f), col, play_label);
  }
  ImGui::PopStyleColor(4);
  ImGui::PopFont();
  if (show_debug_run) {
    ImGui::PushFont(font_, 20.0f * scale);
    const char* text = T("Debug run");
    const float w = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                    ImGui::CalcTextSize(text).x;
    ImGui::SetCursorScreenPos(ImVec2(pos.x + std::max(10 * scale, (size.x - w) * 0.5f),
                                     pos.y + size.y - 54 * scale));
    ImGui::BeginDisabled(game_.Running());
    ImGui::PushStyleColor(ImGuiCol_Text, kSideText);
    if (kLightSide) ImGui::PushStyleColor(ImGuiCol_FrameBg, kButton);
    ImGui::Checkbox((std::string(text) + "##debug_run").c_str(), &debug_run_);
    ImGui::PopStyleColor(kLightSide ? 2 : 1);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * scale, 10 * scale));
      ImGui::BeginTooltip();
      ImGui::PushTextWrapPos(420 * scale);
      ImGui::TextUnformatted(T("For bug reports: the game writes detailed logs, and when it "
                               "closes (or crashes) a summary shows its log and the traces "
                               "taken, with a button to make a report .zip."));
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
      ImGui::PopStyleVar();
    }
    ImGui::PopFont();
  }
  DrawDebugRunSummary(scale);
  bool cancel = false;
  if (can_cancel) {
    ImGui::PushFont(font_, 24.0f * scale);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.12f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.73f, 0.70f, 1.0f));
    ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + size.y - 80 * scale));
    cancel = ImGui::Button((std::string(T("Cancel")) + "##cancel").c_str(),
                           ImVec2(size.x, 48 * scale));
    ImGui::PopStyleColor(4);
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) {
      ImGui::PushFont(font_, 22.0f * scale);
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * scale, 10 * scale));
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(T("Undoes the changes made here and goes back to the game."));
      ImGui::EndTooltip();
      ImGui::PopStyleVar();
      ImGui::PopFont();
    }
  }
  // Restart asks first (progress since the last save is lost).
  if (clicked && restart && !busy) ImGui::OpenPopup("##restart_confirm");
  const bool restart_confirmed = in_game && DrawRestartConfirm(scale);
  // Esc while a confirmation is open closes it (it takes the request).
  const bool esc_resume = std::exchange(resume_requested_, false) && in_game;
  bool play = ((clicked && !restart) || restart_confirmed || esc_resume) && !busy;
  if (play_at_start_ && !busy && !in_game) {
    play_at_start_ = false;
    play = true;
  }
  // Play started the shader build: the game starts once it is done.
  if (play_after_build_ && shader_build_.state != ShaderBuild::kRunning) {
    play_after_build_ = false;
    if (shader_build_.state == ShaderBuild::kDone && !in_game &&
        ShaderCacheFitFor(settings_) == ShaderCacheFit::kReady) {
      play = true;
    } else {
      message_ = T("The shader cache build didn't finish, so the game wasn't started.");
    }
  }
  const bool restart_chosen = restart_confirmed;
  if (cancel) {
    settings_ = opened_settings_;
    std::snprintf(game_data_buffer_, sizeof(game_data_buffer_), "%s", settings_.game_data.c_str());
    capture_flag_.clear();
    pad_capture_ = -1;
    ClosePad();
    SaveSettings();
    playing_ = true;
    // After this frame: the callback may destroy the launcher.
    imgui_drawer()->RemoveDialog(this);
    call_in_ui_thread_deferred_([cb = on_resume_, s = settings_] { cb(s, false); });
    return;
  }
  if (play_hovered && stop) {
    ImGui::PushFont(font_, 22.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * scale, 10 * scale));
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(T("Closes the game: progress since the last save is lost."));
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
    HintText("%s", T("Settings changed here apply the next time the game starts. In "
                                "game, Esc changes them right away."));
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
    ImGui::PopStyleVar();
    ImGui::PopFont();
  }
  if (play_hovered && restart && !busy) {
    ImGui::PushFont(font_, 22.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * scale, 10 * scale));
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(T("Restarts the game: progress since the last save is lost."));
    HintText("%s", T("Esc goes back to the game; the change then applies next time."));
    ImGui::EndTooltip();
    ImGui::PopStyleVar();
    ImGui::PopFont();
  }
  if (play_hovered && busy) {
    // In the launcher's font and size (tooltips otherwise use ImGui's), with
    // what the task is doing.
    std::string detail;
    float fraction = -1.0f;
    if (shader_build_.state == ShaderBuild::kRunning) {
      const int done = shader_build_.done, total = shader_build_.total;
      char text[128];
      if (total) {
        std::snprintf(text, sizeof(text), T("%d of %d shaders"), done, total);
        fraction = float(done) / float(total);
      } else {
        std::snprintf(text, sizeof(text), "%s", T("Reading the game files..."));
        if (shader_build_.packages) {
          fraction = float(shader_build_.read) / float(shader_build_.packages);
        }
      }
      detail = std::string(T("Building the shader cache")) + ": " + text;
    } else {
      const uint64_t total = iso_extract_.total_bytes, done = iso_extract_.done_bytes;
      if (total) fraction = float(double(done) / double(total));
      detail = iso_extract_.Message();
    }
    ImGui::PushFont(font_, 22.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * scale, 10 * scale));
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(T("Wait for the current task to finish"));
    if (!detail.empty()) HintText("%s", detail.c_str());
    if (fraction >= 0.0f) {
      ImGui::ProgressBar(fraction, ImVec2(360 * scale, 8 * scale), "");
    }
    ImGui::EndTooltip();
    ImGui::PopStyleVar();
    ImGui::PopFont();
  }

  if (play && stop) {
    game_.Stop();
    return;
  }
  if (play) {
    settings_.game_data = game_data_buffer_;
    if (!GameDataValid()) {
      message_ = T("Set the game folder in Game data > Folders (it must contain default.xex).");
      page_ = Page::kSaves;
      saves_tab_request_ = kSavesFolders;
      return;
    }
    // Without the shader cache nothing is drawn (a shader missing from it
    // isn't built in game): Play builds it first, then starts the game. A
    // stopped build continues; one for another render resolution starts over.
    const ShaderCacheFit fit = ShaderCacheFitFor(settings_);
    std::error_code ec;
    const std::filesystem::path tool = ShadergenPath();
    if (!in_game && fit != ShaderCacheFit::kReady && !play_without_shaders_ &&
        std::filesystem::is_regular_file(tool, ec)) {
      shader_build_.Start(tool, settings_.game_data, ShaderCachePath(), ShaderDumpDirs(),
                          /*update=*/false, /*fresh=*/fit != ShaderCacheFit::kMissing);
      play_after_build_ = true;
      message_ = T("Building the shader cache: the game starts when it is done.");
      page_ = Page::kSaves;
      saves_tab_request_ = kSavesShaders;
      return;
    }
    capture_flag_.clear();
    pad_capture_ = -1;
    ClosePad();
    SaveSettings();
    if (!in_game && play_here_) {
      // The game takes over this process and its window.
      message_.clear();
      play_without_shaders_ = false;
      playing_ = true;
      imgui_drawer()->RemoveDialog(this);
      call_in_ui_thread_deferred_([cb = play_here_, s = settings_] { cb(s); });
      return;
    }
    if (!in_game) {
      message_.clear();
      // The game inherits this process's environment: Settings > Advanced as now.
      ApplyEnvironment(settings_);
      if (debug_run_) StartDebugRun();
      if (std::string error; !game_.Start(&error)) {
        message_ = error;
        if (debug_run_state_.active) {
          debug_run_state_.active = false;
          settings_.detailed_logs = debug_run_state_.detailed_before;
          ApplyDetailedLogs(settings_.detailed_logs);
          SaveSettings();
        }
      }
      play_without_shaders_ = false;
      return;
    }
    playing_ = true;
    // After this frame: the callback may destroy the launcher.
    imgui_drawer()->RemoveDialog(this);
    call_in_ui_thread_deferred_(
        [cb = on_resume_, s = settings_, restart_chosen] { cb(s, restart_chosen); });
  }
}

float LauncherDialog::DrawPanel(const ImVec2& pos, const ImVec2& size, float scale,
                                float title_inset) {
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 end(pos.x + size.x, pos.y + size.y);
  float band = std::floor(size.y * 0.08f);
  // Where the page goes: between the bands, or inside the background's
  // inner panel.
  ImVec2 content_min(pos.x, pos.y + band), content_max(end.x, end.y - band);
  float title_x = pos.x + 36 * scale;
  if (LauncherThemeFor(settings_.theme).Parchment() && panel_.texture && !OverGame()) {
    // Nine-slice: the frame (outside the slice lines, in image pixels) is
    // scaled uniformly, so it keeps its look at any window size; only the
    // edges' middles and the center stretch.
    constexpr float kSlice[4] = {200, 140, 200, 140};          // left, top, right, bottom
    constexpr float kInner[4] = {222, 165, 1778, 952};         // the inner panel (2000x1125)
    const float iw = panel_.width, ih = panel_.height;
    const float k = std::min(size.x / iw, size.y / ih) * 0.8f;
    const float xs[4] = {pos.x, pos.x + kSlice[0] * k, end.x - kSlice[2] * k, end.x};
    const float ys[4] = {pos.y, pos.y + kSlice[1] * k, end.y - kSlice[3] * k, end.y};
    const float us[4] = {0, kSlice[0] / iw, 1 - kSlice[2] / iw, 1};
    const float vs[4] = {0, kSlice[1] / ih, 1 - kSlice[3] / ih, 1};
    const ImTextureID id = reinterpret_cast<ImTextureID>(panel_.texture.get());
    for (int j = 0; j < 3; ++j) {
      for (int i = 0; i < 3; ++i) {
        draw->AddImage(id, ImVec2(xs[i], ys[j]), ImVec2(xs[i + 1], ys[j + 1]), ImVec2(us[i], vs[j]),
                       ImVec2(us[i + 1], vs[j + 1]));
      }
    }
    // Image pixel -> screen, through the same slices.
    auto map = [](float v, float image_size, float slice0, float slice1, const float* screen) {
      if (v <= slice0) return screen[0] + (screen[1] - screen[0]) * v / slice0;
      if (v >= image_size - slice1)
        return screen[2] + (screen[3] - screen[2]) * (v - (image_size - slice1)) / slice1;
      return screen[1] + (screen[2] - screen[1]) * (v - slice0) / (image_size - slice0 - slice1);
    };
    content_min = ImVec2(map(kInner[0], iw, kSlice[0], kSlice[2], xs),
                         map(kInner[1], ih, kSlice[1], kSlice[3], ys));
    content_max = ImVec2(map(kInner[2], iw, kSlice[0], kSlice[2], xs),
                         map(kInner[3], ih, kSlice[1], kSlice[3], ys));
    band = content_min.y - pos.y;
    title_x = content_min.x;
  } else {
    draw->AddRectFilled(pos, end, U32(kPanelBand));
    draw->AddRectFilled(ImVec2(pos.x, pos.y + band), ImVec2(end.x, end.y - band), U32(kPanel));
  }

  title_x = std::max(title_x, pos.x + title_inset);
  // The page title, centered in the top band.
  const float pad = 36 * scale;
  {
    const char* title = T(CurrentPage().Title());
    ImFont* font = HeadingFont() ? HeadingFont() : ImGui::GetFont();
    const float title_size = std::min(28.0f * scale, band * 0.6f);
    const ImVec2 ts = font->CalcTextSizeA(title_size, FLT_MAX, 0, title);
    draw->AddText(font, title_size, ImVec2(title_x, pos.y + std::floor((band - ts.y) * 0.5f)),
                  U32(kPanelText), title);
  }

  // The page, between the bands.
  const float inner = 22 * scale;
  const float side = LauncherThemeFor(settings_.theme).Parchment() && panel_.texture && !OverGame() ? inner : pad;
  ImGui::SetCursorScreenPos(ImVec2(content_min.x + side, content_min.y + inner));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Text, kPanelText);
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, kPanelTextDim);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, kField);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_CheckMark, kPanelText);
  ImGui::PushStyleColor(ImGuiCol_Button, kField);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, kPopup);
  ImGui::PushStyleColor(ImGuiCol_Header, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_Separator, kPanelBand);
  ImGui::PushStyleColor(ImGuiCol_TableBorderLight, kPanelBand);
  ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, ImVec4(1, 1, 1, 0.07f));
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, kAccent);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0.05f));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, kPanelBand);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, kAccent);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, kAccent);
  ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, ImVec4(0.30f, 0.26f, 0.22f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Tab, kPanelBand);
  ImGui::PushStyleColor(ImGuiCol_TabHovered, kFieldHover);
  ImGui::PushStyleColor(ImGuiCol_TabSelected, kField);
  ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, kAccent);
  ImGui::PushStyleColor(ImGuiCol_SliderGrab, kPanelBand);
  ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, kAccent);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8 * scale, 5 * scale));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10 * scale, 9 * scale));
  // Popups (dropdown lists, tooltips) need padding: the launcher window's 0
  // would otherwise reach them, and clip a list's first and last items.
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * scale, 6 * scale));
  // The game font draws smaller than ImGui's for the same size.
  ImGui::PushFont(font_, (font_ ? 18.0f : 15.0f) * scale);
  // NavFlattened: a controller moves between the sidebar, the page and its
  // tabs as one (FeedGamepadNav).
  if (ImGui::BeginChild("##panel", ImVec2(content_max.x - content_min.x - 2 * side,
                                          content_max.y - content_min.y - 2 * inner),
                        ImGuiChildFlags_NavFlattened)) {
    // Controls > Setup holds the controller open only while shown.
    if (page_ != Page::kControls && setup_) setup_.reset();
    page_tabs_.clear();
    page_tab_shown_ = -1;
    page_tabs_of_ = page_;
    // Pages without tabs take the cursor at once; the others in their tab.
    if (!CurrentPage().Tabbed()) FocusPanelHere();
    CurrentPage().Draw(*this, scale);
  }
  ImGui::EndChild();
  ImGui::PopFont();
  ImGui::PopStyleVar(3);
  ImGui::PopStyleColor(28);
  return band;
}

namespace {
void SubHeading(ImFont* font, const char* text, float scale) {
  ImGui::Spacing();
  ImGui::PushFont(font, 19.0f * scale);
  ImGui::TextUnformatted(text);
  ImGui::PopFont();
}

// "(set by command line)" after a control whose flag was set elsewhere, or
// on the next line (at `next_line_x` if given) when the row has no room left:
// wrapped into the little space after a full-width row, it stood one letter
// per line and pushed the rest of the page down.
bool LockedNote(std::string_view flag, float next_line_x = -1) {
  if (!SetElsewhere(flag)) return false;
  const char* note = rex::cvar::GetFlagSource(flag) == rex::cvar::Source::kCommandLine
                         ? T("(set by command line)")
                         : T("(set by config)");
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(note).x) {
    ImGui::NewLine();
    if (next_line_x >= 0) ImGui::SetCursorPosX(next_line_x);
  }
  HintText("%s", note);
  return true;
}
}  // namespace

namespace {

// Controller rows, in pad_remap.h order.
constexpr const char* kPadLabels[input::kPadControlCount] = {
    "A",          "B",           "X",          "Y",
    "Left shoulder", "Right shoulder", "Left trigger", "Right trigger",
    "Back",       "Start",       "Left stick press", "Right stick press",
    "D-pad up",   "D-pad down",  "D-pad left", "D-pad right",
};

// The button prompts chosen (Controls > Controller): the buttons go by that
// family's names and art (pad_style.h). Set as the Controls pages draw.
const PadStyle* g_pad_style = &PadStyleFor(false);

// The family's name for one written the Xbox way (short or long), or null.
const char* PsName(std::string_view xbox) {
  const char* to = g_pad_style->Rename(xbox);
  if (!to) return nullptr;
  // Cross, Circle... are words; L1, Select... are printed on the pad.
  return std::string_view(to).size() > 3 && std::string_view(to) != "Select" ? T(to) : to;
}

// A button's label: its PlayStation name when those are chosen, else `xbox`
// translated.
const char* ButtonLabel(const char* xbox) {
  const char* ps = PsName(xbox);
  return ps ? ps : TPad(xbox);
}

const char* PadShort(int control) {
  const char* xbox = PadStyleFor(false).Short(control);
  if (const char* ps = PsName(xbox)) return ps;
  // Back/Start/LB... are printed on the pad; the d-pad directions are words.
  return control >= input::kPadUp ? T(xbox) : xbox;
}

// The menu button's buttons (input::SetMenuButtons): "Back + Start", "Off".
std::string MenuLabel(uint16_t buttons) {
  if (!buttons) return T("Off");
  std::string out;
  auto add = [&](const char* name) {
    if (!out.empty()) out += " + ";
    out += name;
  };
  if (buttons & rex::input::X_INPUT_GAMEPAD_GUIDE) add(g_pad_style->PlayStation() ? g_pad_style->Guide() : T(g_pad_style->Guide()));
  for (int c = 0; c < input::kPadControlCount; ++c) {
    if (input::PadControlBit(c) & buttons) add(PadShort(c));
  }
  return out;
}

// The width of a button with this text.
float ButtonWidth(const char* text) {
  return ImGui::CalcTextSize(text).x + 2 * ImGui::GetStyle().FramePadding.x;
}

// Labelled rows: label_w > 0 puts the field beside its label (and its hints
// under the field); 0 stacks them, each below its label. The pages stack
// always (StackedColumn), so the layout is the same at any window size or
// zoom.
void LabelGap(float label_w) {
  if (label_w > 0) ImGui::SameLine(label_w);
}
void ColumnX(float label_w) {
  if (label_w > 0) ImGui::SetCursorPosX(label_w);
}
float StackedColumn(float /*label_w*/, float /*field_w*/) { return 0.0f; }
// A hint after the item on this line, wrapped; on the next line (at
// next_line_x when > 0) when too little of the line is left.
void HintBeside(const char* text, float next_line_x, float min_w) {
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < std::min(ImGui::CalcTextSize(text).x, min_w)) {
    ImGui::NewLine();
    ColumnX(next_line_x);
  }
  ImGui::PushTextWrapPos(0);
  HintText("%s", text);
  ImGui::PopTextWrapPos();
}
// A scrolling table's height when the page has too little room left for it:
// most of the page's visible height (the page scrolls to show it all), at
// least a few rows.
float PadTableHeight(float scale) {
  return std::max(ImGui::GetWindowHeight() * 0.8f, 160 * scale);
}
// A field's width: as given, or the whole line when that's narrower.
float FieldWidth(float /*label_w*/, float width) {
  return ImGui::GetContentRegionAvail().x < width ? -FLT_MIN : width;
}

// Opens `folder` in the file manager.
bool OpenFolder(const std::filesystem::path& folder) {
  return platform::OpenPath(folder.string());
}

// ImGui's table header in light text on a dark band (readable on the panel).
void HeadersRow() {
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.92f, 0.86f, 1.0f));
  ImGui::TableHeadersRow();
  ImGui::PopStyleColor();
}

// A progress bar whose text stays readable over both the filled part (light
// text) and the empty part (dark text).
void ProgressBarText(float fraction, float height, const char* text) {
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x;
  ImGui::Dummy(ImVec2(width, height));
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 end(pos.x + width, pos.y + height);
  const float split = pos.x + width * std::clamp(fraction, 0.0f, 1.0f);
  draw->AddRectFilled(pos, end, ImGui::GetColorU32(ImGuiCol_FrameBg));
  draw->AddRectFilled(pos, ImVec2(split, end.y), ImGui::GetColorU32(ImGuiCol_PlotHistogram));
  const ImVec2 ts = ImGui::CalcTextSize(text);
  const ImVec2 at(pos.x + (width - ts.x) * 0.5f, pos.y + (height - ts.y) * 0.5f);
  draw->PushClipRect(pos, ImVec2(split, end.y), true);
  draw->AddText(at, IM_COL32(250, 246, 238, 255), text);
  draw->PopClipRect();
  draw->PushClipRect(ImVec2(split, pos.y), end, true);
  draw->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), text);
  draw->PopClipRect();
}

// The page's "Reset to defaults" button, on its own line at the end.
bool ResetButton(const char* id) {
  ImGui::Spacing();
  ImGui::PushID(id);
  const bool clicked = ImGui::Button(T("Reset to defaults"));
  ImGui::PopID();
  return clicked;
}

}  // namespace

bool LauncherDialog::ReadPad(rex::input::X_INPUT_GAMEPAD* out) {
  using namespace rex::input;
  if (!pad_subsystem_) {
    // Released when the launcher closes, before the game's SDL driver starts
    // (it opens the pads from the add events SDL sends at init).
    pad_subsystem_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!pad_subsystem_) return false;
  }
  SDL_UpdateGamepads();
  if (pad_ && !SDL_GamepadConnected(pad_)) ClosePad();
  if (!pad_) {
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
      if (count > 0) pad_ = SDL_OpenGamepad(ids[0]);
      SDL_free(ids);
    }
    if (!pad_) return false;
    const char* name = SDL_GetGamepadName(pad_);
    pad_name_ = name ? name : "";
  }
  // As the SDK's SDL driver converts them (sdl_input_driver.cpp).
  static constexpr uint16_t kButtons[] = {
      X_INPUT_GAMEPAD_A,           X_INPUT_GAMEPAD_B,          X_INPUT_GAMEPAD_X,
      X_INPUT_GAMEPAD_Y,           X_INPUT_GAMEPAD_BACK,       X_INPUT_GAMEPAD_GUIDE,
      X_INPUT_GAMEPAD_START,       X_INPUT_GAMEPAD_LEFT_THUMB, X_INPUT_GAMEPAD_RIGHT_THUMB,
      X_INPUT_GAMEPAD_LEFT_SHOULDER, X_INPUT_GAMEPAD_RIGHT_SHOULDER, X_INPUT_GAMEPAD_DPAD_UP,
      X_INPUT_GAMEPAD_DPAD_DOWN,   X_INPUT_GAMEPAD_DPAD_LEFT,  X_INPUT_GAMEPAD_DPAD_RIGHT,
  };
  uint16_t buttons = 0;
  for (int i = 0; i < int(std::size(kButtons)); ++i) {
    if (SDL_GetGamepadButton(pad_, SDL_GamepadButton(i))) buttons |= kButtons[i];
  }
  *out = {};
  out->buttons = buttons;
  out->thumb_lx = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTX);
  out->thumb_ly = int16_t(~SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTY));
  out->thumb_rx = SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHTX);
  out->thumb_ry = int16_t(~SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHTY));
  out->left_trigger = uint8_t(SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >> 7);
  out->right_trigger = uint8_t(SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7);
  return true;
}

void LauncherDialog::ClosePad() {
  if (pad_) SDL_CloseGamepad(pad_);
  pad_ = nullptr;
  pad_name_.clear();
}

void LauncherDialog::SetPadSource(int target, int source) {
  input::PadMap map = PadMapFrom(settings_);
  // Swap with the button that had it, so every button stays reachable.
  for (int other = 0; other < input::kPadControlCount; ++other) {
    if (other != target && map[other] == source) map[other] = map[target];
  }
  map[target] = uint8_t(source);
  settings_.pad.clear();
  for (int t = 0; t < input::kPadControlCount; ++t) {
    if (map[t] != t) settings_.pad[input::PadControlName(t)] = input::PadControlName(map[t]);
  }
  input::SetPadMap(map);
  SaveSettings();
}

void LauncherDialog::DrawControls(float scale) {
  if (ImGui::BeginTabBar("##controls_tabs")) {
    // Test: the live view. Controller: bindings, deadzones, vibration.
    for (int tab = 0; tab < 2; ++tab) {
      page_tabs_.push_back(tab);  // Test takes the controller only once started
      if (!ImGui::BeginTabItem(T(tab == 0 ? "Test" : "Controller"), nullptr,
                               controls_tab_request_ == tab ? ImGuiTabItemFlags_SetSelected : 0)) {
        continue;
      }
      if (controls_tab_ == 2) capture_flag_.clear();
      if (controls_tab_ != tab) pad_capture_ = -1;
      controls_tab_ = tab;
      if (controls_tab_request_ < 0 || controls_tab_request_ == tab) FocusPanelHere();
      ImGui::Spacing();
      // The contents scroll under the tab bar, which stays put.
      if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) DrawController(scale, /*test=*/tab == 0);
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    page_tabs_.push_back(2);
    if (ImGui::BeginTabItem(T("Keyboard"), nullptr,
                            controls_tab_request_ == 2 ? ImGuiTabItemFlags_SetSelected : 0)) {
      if (controls_tab_ != 2) pad_capture_ = -1;
      controls_tab_ = 2;
      if (controls_tab_request_ < 0 || controls_tab_request_ == 2) FocusPanelHere();
      ImGui::Spacing();
      if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) DrawKeyboard(scale);
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    // Setup: maps a controller SDL reads wrongly (controller_setup.h). It
    // takes the controller only while asking for a button, so LB / RB reach
    // it like the other tabs.
    page_tabs_.push_back(3);
    if (ImGui::BeginTabItem(T("Setup"), nullptr,
                            controls_tab_request_ == 3 ? ImGuiTabItemFlags_SetSelected : 0)) {
      if (controls_tab_ != 3) {
        pad_capture_ = -1;
        capture_flag_.clear();
        ClosePad();
      }
      controls_tab_ = 3;
      if (controls_tab_request_ < 0 || controls_tab_request_ == 3) FocusPanelHere();
      if (!setup_) setup_ = std::make_unique<ControllerSetup>();
      ImGui::Spacing();
      setup_->SetStyle(PadStyleFor(settings_.button_prompts == game::kButtonsPs3));
      setup_->SetArt([this, scale](int art, ImVec2 p, float side) { DrawRowArt(art, p, side, scale); });
      setup_->SetRow([this, scale](int control, const char* name, const std::string& value,
                                   int tone) {
        return BoxRow("##row", control, name, value, RowTone(tone), -1, scale);
      });
      if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) {
        setup_->Draw(scale);
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    } else if (setup_) {
      setup_.reset();
    }
    // Extras: the button prompts and Turbo.
    page_tabs_.push_back(4);
    if (ImGui::BeginTabItem(T("Extras"), nullptr,
                            controls_tab_request_ == 4 ? ImGuiTabItemFlags_SetSelected : 0)) {
      if (controls_tab_ != 4) {
        pad_capture_ = -1;
        capture_flag_.clear();
      }
      controls_tab_ = 4;
      if (controls_tab_request_ < 0 || controls_tab_request_ == 4) FocusPanelHere();
      ImGui::Spacing();
      if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) DrawControlExtras(scale);
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    controls_tab_request_ = -1;
    page_tab_shown_ = controls_tab_;
    ImGui::EndTabBar();
  }
}

void LauncherDialog::DrawControlExtras(float scale) {
  g_pad_style = &PadStyleFor(settings_.button_prompts == game::kButtonsPs3);
  const float label_w = StackedColumn(220 * scale, 400 * scale);

  // The game's button glyphs: Xbox 360 or PlayStation 3 (game/button_prompts.h).
  // Read at the next game start.
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Button prompts"));
  LabelGap(label_w);
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  {
    const char* kPrompts[] = {"Xbox 360", "PlayStation 3"};
    const uint32_t current = std::min<uint32_t>(settings_.button_prompts, 1);
    if (ImGui::BeginCombo("##button_prompts", kPrompts[current])) {
      for (uint32_t i = 0; i < 2; ++i) {
        if (ImGui::Selectable(kPrompts[i], current == i) && current != i) {
          settings_.button_prompts = i;
          SaveSettings();
        }
      }
      ImGui::EndCombo();
    }
  }


  // Held buttons repeat (controller, after the remap).
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Turbo"));
  LabelGap(label_w);
  {
    struct TurboButton {
      const char* name;
      input::PadControl control;
    };
    static const TurboButton kTurbo[] = {{"A", input::kPadA},   {"B", input::kPadB},
                                         {"X", input::kPadX},   {"Y", input::kPadY},
                                         {"LB", input::kPadLB}, {"RB", input::kPadRB}};
    bool first = true;
    for (const auto& b : kTurbo) {
      if (!first) {
        // A narrow window: the rest on the next line.
        const float w = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                        ImGui::CalcTextSize(PadShort(b.control)).x;
        ImGui::SameLine(0, 18 * scale);
        if (ImGui::GetContentRegionAvail().x < w) {
          ImGui::NewLine();
          ColumnX(label_w);
        }
      }
      first = false;
      bool on = settings_.turbo & (1u << b.control);
      if (ImGui::Checkbox(PadShort(b.control), &on)) {
        settings_.turbo = on ? settings_.turbo | (1u << b.control) : settings_.turbo & ~(1u << b.control);
        input::SetTurboControls(settings_.turbo);
        SaveSettings();
      }
    }
  }
  ColumnX(label_w);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Hold a ticked button instead of mashing it (controller only)."));
  ImGui::PopTextWrapPos();
}

void LauncherDialog::DrawController(float scale, bool test) {
  g_pad_style = &PadStyleFor(settings_.button_prompts == game::kButtonsPs3);
  using rex::input::X_INPUT_GAMEPAD;
  X_INPUT_GAMEPAD raw = {};
  const bool connected = ReadPad(&raw);
  const input::PadMap map = PadMapFrom(settings_);
  X_INPUT_GAMEPAD mapped = raw;
  input::RemapPad(mapped, map);

  if (connected) {
    ImGui::Text(T("Controller: %s"), pad_name_.empty() ? "?" : pad_name_.c_str());
  } else {
    HintText("%s", T("No controller found. Connect one to test it here."));
  }
  // How the controller moves through this menu (launcher_nav.h).
  if (!test) {
    ImGui::Spacing();
    const float label_w = StackedColumn(220 * scale, 400 * scale);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(T("Cursor"));
    LabelGap(label_w);
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    // The looks (launcher_nav.h kCursorLooks), the game's first.
    const char* kNames[] = {T("The game's"), T("Ring"), T("Arrow")};
    static_assert(std::size(kNames) == std::size(kCursorLooks));
    int current = 0;
    while (current < int(std::size(kCursorLooks)) && settings_.pad_cursor != kCursorLooks[current]) ++current;
    if (current == int(std::size(kCursorLooks))) current = 0;
    if (ImGui::BeginCombo("##pad_cursor", kNames[current])) {
      for (int i = 0; i < int(std::size(kNames)); ++i) {
        if (ImGui::Selectable(kNames[i], current == i) && current != i) {
          settings_.pad_cursor = kCursorLooks[i];
          SaveSettings();
        }
      }
      ImGui::EndCombo();
    }
    HintText("%s", current == 0 && !cursor_art_.texture
                       ? T("The left stick moves a cursor, A clicks, the right stick scrolls. "
                           "The game's cursor shows once the game folder is set (a ring until then).")
                       : T("The left stick moves a cursor, A clicks, the right stick scrolls."));
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(T("Cursor speed"));
    LabelGap(label_w);
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    ImGui::SliderInt("##pad_cursor_speed", &settings_.pad_cursor_speed, 25, 300, "%d%%",
                     ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveSettings();
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(T("Cursor size"));
    LabelGap(label_w);
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    ImGui::SliderInt("##pad_cursor_size", &settings_.pad_cursor_size, 50, 250, "%d%%",
                     ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveSettings();
    ImGui::Spacing();
  }
  // The test, the deadzones and vibration are in a dialog: the tab only
  // opens it, so landing on the tab leaves the controller to the menu.
  if (test) {
    if (ImGui::Button(T("Test the controller"))) pad_test_dialog_ = pad_test_on_ = true;
    ImGui::PushTextWrapPos(0);
    HintText("%s", T("Shows every button and stick as the game sees them, with the stick "
                     "deadzones and vibration to set."));
    ImGui::PopTextWrapPos();
  }

  // Rebinding: the first control pressed after the click.
  // The Menu row: the buttons pressed together, set once they're all up.
  // The Trace row the same way.
  if ((pad_capture_ == kCaptureMenu || pad_capture_ == kCaptureTrace) && connected) {
    const uint16_t down = uint16_t(raw.buttons);
    pad_capture_held_ &= down;
    menu_capture_ |= down & ~uint16_t(pad_capture_held_);
    if (menu_capture_ && !(down & menu_capture_)) {
      if (pad_capture_ == kCaptureMenu) {
        settings_.menu_button = menu_capture_;
        input::SetMenuButtons(menu_capture_);
      } else {
        settings_.trace_button = menu_capture_;
        input::SetTraceButtons(menu_capture_);
      }
      SaveSettings();
      pad_capture_ = -1;
    }
  } else if (pad_capture_ >= 0 && pad_capture_ < input::kPadControlCount && connected) {
    uint32_t down = 0;
    for (int c = 0; c < input::kPadControlCount; ++c) {
      if (input::PadDown(raw, c)) down |= 1u << c;
    }
    pad_capture_held_ &= down;  // released ones may be pressed again
    const uint32_t fresh = down & ~pad_capture_held_;
    if (fresh) {
      SetPadSource(pad_capture_, std::countr_zero(fresh));
      pad_capture_ = -1;
    }
  }

  ImDrawList* draw = ImGui::GetWindowDrawList();  // the dialog's, for the test
  ImU32 line = U32(kPanelText), accent = U32(kAccent), field = U32(kField);
  ImU32 dim = kPadDim;
  ImU32 moved = U32(kPanelText) & 0xA0FFFFFF;  // a stick's dot, moved
  if (test) {
  if (pad_test_dialog_ && !ImGui::IsPopupOpen("##pad_test")) ImGui::OpenPopup("##pad_test");
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(1180 * scale, viewport->Size.x * 0.94f),
                                  std::min(960 * scale, viewport->Size.y * 0.94f)),
                           ImGuiCond_Always);
  // Dark, as Controls > Setup's "press it now" dialog: light text, dark
  // fields and buttons, an accent border.
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * scale, 18 * scale));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2.0f * scale);
  const ImVec4 kDarkText(0.96f, 0.94f, 0.90f, 1.0f), kDarkField(0.24f, 0.22f, 0.21f, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.11f, 0.10f, 0.10f, 0.98f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.60f));
  ImGui::PushStyleColor(ImGuiCol_Text, kDarkText);
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.74f, 0.71f, 0.66f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.80f, 0.33f, 0.18f, 0.9f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, kDarkField);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.32f, 0.29f, 0.27f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.38f, 0.34f, 0.31f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0.90f, 0.42f, 0.26f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.30f, 0.27f, 0.25f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.42f, 0.37f, 0.33f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  constexpr int kDarkColors = 13;
  const bool open = ImGui::BeginPopupModal("##pad_test", nullptr,
                                           ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_NoResize);
  if (!open) {
    ImGui::PopStyleColor(kDarkColors);
    ImGui::PopStyleVar(2);
    pad_test_dialog_ = pad_test_on_ = false;  // closed some other way
    return;
  }
  // Closed by Esc or Close below. Holding B only gives the controller back
  // to the menu: the dialog stays, its sliders usable.
  if (!pad_test_dialog_ || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    pad_test_dialog_ = pad_test_on_ = false;
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    ImGui::PopStyleColor(kDarkColors);
    ImGui::PopStyleVar(2);
    return;
  }
  draw = ImGui::GetWindowDrawList();
  line = U32(kDarkText), field = U32(kDarkField), dim = IM_COL32(255, 255, 255, 30);
  moved = U32(ImVec4(0.74f, 0.71f, 0.66f, 1.0f));
  {
    ImGui::PushFont(HeadingFont(), ImGui::GetFontSize() * 1.5f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(T("Controller test"));
    ImGui::PopFont();
    // Close, at the band's right.
    const float close_w = ButtonWidth(T("Close"));
    ImGui::SameLine(ImGui::GetContentRegionMax().x - close_w);
    if (ImGui::Button(T("Close"))) pad_test_dialog_ = pad_test_on_ = false;
    if (!connected) {
      HintText("%s", T("No controller found. Connect one to test it here."));
    } else if (pad_test_on_) {
      HintText(T("Hold %s for a second to use the menu with the controller again."),
               g_pad_style->PlayStation() ? T(g_pad_style->BackButton()) : g_pad_style->BackButton());
    } else {
      if (ImGui::Button(T("Test the buttons again"))) pad_test_on_ = true;
      ImGui::SameLine();
      HintText("%s", T("The controller moves the menu meanwhile."));
    }
  }
  // Live view: triggers, sticks (deadzone shaded) and what the game sees.
  // Drawn at `vs`: as large as the dialog holds (up to twice the page's
  // scale), smaller than the page's when it's narrow (a phone, a large zoom);
  // its text at the page's size or smaller.
  float vs = scale;
  {
    const float radius = 46, bar_w = 16, gap = 24, chip_w = 58, chip_gap = 6;
    const float cell = (radius * 2 - 2 * chip_gap) / 3, step = cell + chip_gap;
    const float grid_w = 2 * cell + 4 * step + 1.5f * gap + 3 * chip_w + 2 * chip_gap;
    const float sticks_w = 2 * std::max(bar_w, chip_w) + 4 * radius + 3 * gap;
    const float avail = ImGui::GetContentRegionAvail().x;
    vs = std::min(scale * 2.0f, avail / std::max(grid_w, sticks_w));
    // And short enough for the whole test to show without scrolling (phones,
    // a landscape Deck): the view, then its hint and the three rows below.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float below = 3 * ImGui::GetFrameHeightWithSpacing() +
                        2 * ImGui::GetTextLineHeightWithSpacing() + 3 * style.ItemSpacing.y;
    const float view_h_at_1 = 3 * cell + 2 * chip_gap + 12 + 26 + 8 + radius * 2 + 6 +
                              ImGui::GetTextLineHeight() / scale;
    const float avail_h = ImGui::GetContentRegionAvail().y - below - style.ItemSpacing.y;
    if (avail_h > 0) vs = std::max(std::min(vs, avail_h / view_h_at_1), scale * 0.5f);
  }
  ImGui::PushFont(nullptr, ImGui::GetFontSize() * std::min(vs, scale) / scale);
  ImGui::Spacing();
  const float radius = 46 * vs, bar_w = 16 * vs, gap = 24 * vs;
  const float chip_w = 58 * vs, chip_h = 26 * vs, chip_gap = 6 * vs;
  {
    // Centred in the dialog.
    const float c = (radius * 2 - 2 * chip_gap) / 3, st = c + chip_gap;
    const float w = std::max(2 * c + 4 * st + 1.5f * gap + 3 * chip_w + 2 * chip_gap,
                             2 * std::max(bar_w, chip_w) + 4 * radius + 3 * gap);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0f, (ImGui::GetContentRegionAvail().x - w) * 0.5f));
  }
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  // Top to bottom: the buttons laid out as on a controller (a 3-row grid),
  // the shoulder and stick buttons, then their triggers and sticks. The
  // grid and the sticks are centred on each other.
  const float cell = (radius * 2 - 2 * chip_gap) / 3;  // the grid's square keys
  const float step = cell + chip_gap;
  const float grid_h = 3 * cell + 2 * chip_gap;
  const float grid_w = 2 * cell + 4 * step + 1.5f * gap + 3 * chip_w + 2 * chip_gap;
  const float sticks_w = 2 * std::max(bar_w, chip_w) + 4 * radius + 3 * gap;
  const float view_w = std::max(grid_w, sticks_w);
  const float grid_x = origin.x + (view_w - grid_w) * 0.5f;
  const float shoulder_y = origin.y + grid_h + 12 * vs;
  const float top = shoulder_y + chip_h + 8 * vs;
  const float view_h = grid_h + 12 * vs + chip_h + 8 * vs + radius * 2 +
                       ImGui::GetTextLineHeight() + 6 * vs;
  ImGui::Dummy(ImVec2(0, view_h));
  // A control's art (PadArt) fitted in a..b by its visible part: lit on the
  // accent while down, dimmer while not. False: no art (drawn as text).
  // `backdrop`: the accent behind it while down; else (the D-pad's pressed
  // arms, drawn over its picture) the art itself in the accent.
  auto draw_art = [&](const Image* image, ImVec2 a, ImVec2 b, bool down, bool backdrop = true) {
    if (!image) return false;
    const float vw = image->width * (image->uv1.x - image->uv0.x);
    const float vh = image->height * (image->uv1.y - image->uv0.y);
    if (vw <= 0 || vh <= 0) return false;
    const float k = std::min((b.x - a.x) / vw, (b.y - a.y) / vh);
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const ImVec2 p0(c.x - vw * k * 0.5f, c.y - vh * k * 0.5f), p1(c.x + vw * k * 0.5f, c.y + vh * k * 0.5f);
    if (down && backdrop) {
      const float round = std::min(p1.x - p0.x, p1.y - p0.y) * 0.5f;
      draw->AddRectFilled(p0, p1, accent, round);
    }
    const ImU32 tint = !down ? IM_COL32(255, 255, 255, 150)
                       : backdrop ? IM_COL32(255, 255, 255, 255)
                                  : accent;
    draw->AddImage(reinterpret_cast<ImTextureID>(image->texture.get()), p0, p1, image->uv0,
                   image->uv1, tint);
    return true;
  };
  auto art = [&](int control, ImVec2 a, ImVec2 b, bool down) {
    return draw_art(PadArt(control), a, b, down);
  };
  auto chip = [&](float cx, float y, const char* label, bool down, int control = -1) {
    const ImVec2 a(cx - chip_w * 0.5f, y), b(cx + chip_w * 0.5f, y + chip_h);
    if (control >= 0 && art(control, a, b, down)) return;
    draw->AddRectFilled(a, b, down ? accent : field, 4 * vs);
    draw->AddRect(a, b, line, 4 * vs);
    const ImVec2 ts = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(cx - ts.x * 0.5f, y + (chip_h - ts.y) * 0.5f),
                  down ? IM_COL32(250, 246, 238, 255) : line, label);
  };
  // Buttons as the game sees them (after the remap).
  auto pad_chip = [&](float cx, float y, int c) {
    chip(cx, y, PadShort(c), input::PadDown(mapped, c), c);
  };
  float x = origin.x + (view_w - sticks_w) * 0.5f;
  auto trigger = [&](uint8_t value, const char* label, int shoulder, bool right) {
    const float col_w = std::max(bar_w, chip_w);
    const float bx = x + (col_w - bar_w) * 0.5f;
    // The shoulder's art the size of the trigger's under the well (an
    // lh square, as Android's), not a chip's: a chip's made LB / RB tower
    // over LT / RT.
    {
      const float lh = ImGui::GetTextLineHeight() * 1.25f;
      const float cx = x + col_w * 0.5f, cy = shoulder_y + chip_h * 0.5f;
      const float hw = std::min(lh, chip_w) * 0.5f, hh = std::min(lh, chip_h) * 0.5f;
      if (!art(shoulder, ImVec2(cx - hw, cy - hh), ImVec2(cx + hw, cy + hh), input::PadDown(mapped, shoulder))) {
        pad_chip(cx, shoulder_y, shoulder);
      }
    }
    const ImVec2 a(bx, top), b(bx + bar_w, top + radius * 2);
    draw->AddRectFilled(a, b, field);
    const float fill = (b.y - a.y) * value / 255.0f;
    draw->AddRectFilled(ImVec2(a.x, b.y - fill), b,
                        value > rex::input::X_INPUT_GAMEPAD_TRIGGER_THRESHOLD ? accent : dim);
    draw->AddRect(a, b, line);
    // Its name under it: the art, else the text.
    const float lh = ImGui::GetTextLineHeight() * 1.25f;
    const ImVec2 la(x + col_w * 0.5f - lh, b.y + 2 * vs), lb(x + col_w * 0.5f + lh, b.y + 2 * vs + lh);
    if (!draw_art(PadArtFile(*g_pad_style, g_pad_style->TriggerArt(right)), la, lb,
                  value > rex::input::X_INPUT_GAMEPAD_TRIGGER_THRESHOLD)) {
      const ImVec2 ts = ImGui::CalcTextSize(label);
      draw->AddText(ImVec2(bx + (bar_w - ts.x) * 0.5f, b.y + 4 * vs), line, label);
    }
    x += col_w + gap;
  };
  // L3 / R3 light the stick itself (no chips of their own); moved, its dot
  // takes a dimmer tone, so orange stays the press's.
  auto stick = [&](int16_t sx, int16_t sy, double deadzone, const char* label, int press) {
    const bool pressed = input::PadDown(mapped, press);
    const ImVec2 c(x + radius, top + radius);
    draw->AddCircleFilled(c, radius, pressed ? accent : field, 48);
    if (deadzone > 0) draw->AddCircleFilled(c, float(radius * deadzone), dim, 32);
    draw->AddCircle(c, radius, line, 48);
    const float fx = sx / 32767.0f, fy = -sy / 32767.0f;
    const bool moving = std::sqrt(fx * fx + fy * fy) > deadzone;
    draw->AddCircleFilled(ImVec2(c.x + fx * radius, c.y + fy * radius), 6 * vs,
                          moving && !pressed ? moved : line, 16);
    char text[48];
    std::snprintf(text, sizeof(text), "%s  %+.2f %+.2f", label, fx, -fy);
    draw->AddText(ImVec2(x, top + radius * 2 + 4 * vs), line, text);
    x += radius * 2 + gap;
  };
  trigger(mapped.left_trigger, g_pad_style->LeftTrigger(), input::kPadLB, false);
  stick(raw.thumb_lx, raw.thumb_ly, settings_.deadzone_left, "L", input::kPadLS);
  stick(raw.thumb_rx, raw.thumb_ry, settings_.deadzone_right, "R", input::kPadRS);
  trigger(mapped.right_trigger, g_pad_style->RightTrigger(), input::kPadRB, true);
  // The other buttons laid out as on a controller, in the 3-row grid on top:
  // the d-pad's diamond, Back / Guide / Start, the face buttons' diamond.
  {
    const float glyph = cell * 0.22f;
    const ImU32 lit = IM_COL32(250, 246, 238, 255);
    auto key = [&](float cx, float cy, bool down) {
      const ImVec2 a(cx - cell * 0.5f, cy - cell * 0.5f), b(cx + cell * 0.5f, cy + cell * 0.5f);
      draw->AddRectFilled(a, b, down ? accent : field, 4 * vs);
      draw->AddRect(a, b, line, 4 * vs);
      return down ? lit : line;
    };
    auto label_key = [&](float cx, float cy, int c, const char* label) {
      const ImU32 col = key(cx, cy, input::PadDown(mapped, c));
      const ImVec2 ts = ImGui::CalcTextSize(label);
      draw->AddText(ImVec2(cx - ts.x * 0.5f, cy - ts.y * 0.5f), col, label);
    };
    // dx, dy: the arrow's direction.
    auto arrow_key = [&](float cx, float cy, int c, float dx, float dy) {
      const ImU32 col = key(cx, cy, input::PadDown(mapped, c));
      const ImVec2 tip(cx + dx * glyph, cy + dy * glyph);
      const ImVec2 l(cx - dx * glyph * 0.6f - dy * glyph, cy - dy * glyph * 0.6f - dx * glyph);
      const ImVec2 r(cx - dx * glyph * 0.6f + dy * glyph, cy - dy * glyph * 0.6f + dx * glyph);
      draw->AddTriangleFilled(tip, l, r, col);
    };
    const float y1 = origin.y + step + cell * 0.5f;  // the middle row
    // D-pad.
    const float dx = grid_x + cell * 0.5f + step;  // its centre column
    // Its picture, the pressed arms over it in the accent; else 4 arrow keys.
    {
      const float half = step + cell * 0.5f;
      const ImVec2 a(dx - half, y1 - half), b(dx + half, y1 + half);
      constexpr int kDirs[4] = {input::kPadUp, input::kPadDown, input::kPadLeft, input::kPadRight};
      if (draw_art(PadArtFile(*g_pad_style, g_pad_style->DpadArt(-1)), a, b, false)) {
        for (int d = 0; d < 4; ++d) {
          if (input::PadDown(mapped, kDirs[d])) {
            draw_art(PadArtFile(*g_pad_style, g_pad_style->DpadArt(d)), a, b, true, false);
          }
        }
      } else {
        arrow_key(dx, y1 - step, input::kPadUp, 0, -1);
        arrow_key(dx - step, y1, input::kPadLeft, -1, 0);
        arrow_key(dx + step, y1, input::kPadRight, 1, 0);
        arrow_key(dx, y1 + step, input::kPadDown, 0, 1);
      }
    }
    // Back, Guide, Start.
    float mx = dx + step + cell * 0.5f + gap * 0.75f + chip_w * 0.5f;
    chip(mx, y1 - chip_h * 0.5f, PadShort(input::kPadBack), input::PadDown(mapped, input::kPadBack),
         input::kPadBack);
    mx += chip_w + chip_gap;
    // Guide never reaches the game: as the controller has it (the menu button can use it).
    {
      // A bit bigger than Back and Start.
      const bool down = (uint16_t(raw.buttons) & rex::input::X_INPUT_GAMEPAD_GUIDE) != 0;
      const float guide_h = chip_h * 1.5f;
      const float gy = y1 - guide_h * 0.5f;
      if (draw_art(PadArtFile(*g_pad_style, g_pad_style->GuideArt()), ImVec2(mx - chip_w * 0.5f, gy),
                   ImVec2(mx + chip_w * 0.5f, gy + guide_h), down)) {
        // The PS button's art is a plain round button: its name on it.
        if (g_pad_style->PlayStation()) {
          const ImVec2 ts = ImGui::CalcTextSize(g_pad_style->Guide());
          draw->AddText(ImVec2(mx - ts.x * 0.5f, gy + (guide_h - ts.y) * 0.5f),
                        down ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 150),
                        g_pad_style->Guide());
        }
      } else {
        chip(mx, y1 - chip_h * 0.5f, g_pad_style->PlayStation() ? g_pad_style->Guide() : T(g_pad_style->Guide()),
             down);
      }
    }
    mx += chip_w + chip_gap;
    chip(mx, y1 - chip_h * 0.5f, PadShort(input::kPadStart), input::PadDown(mapped, input::kPadStart),
         input::kPadStart);
    // Face buttons: PlayStation shapes, or the Xbox letters.
    const float fx = mx + chip_w * 0.5f + gap * 0.75f + cell * 0.5f + step;
    struct Face {
      int control;
      float x, y;
    };
    const Face faces[] = {{input::kPadY, fx, y1 - step}, {input::kPadX, fx - step, y1},
                          {input::kPadB, fx + step, y1}, {input::kPadA, fx, y1 + step}};
    for (const Face& f : faces) {
      const float half = cell * 0.5f;
      if (art(f.control, ImVec2(f.x - half, f.y - half), ImVec2(f.x + half, f.y + half),
              input::PadDown(mapped, f.control))) {
        continue;
      }
      if (!g_pad_style->PlayStation()) {
        label_key(f.x, f.y, f.control, PadShort(f.control));
        continue;
      }
      const ImU32 col = key(f.x, f.y, input::PadDown(mapped, f.control));
      const float g = glyph * 1.1f, w = 2 * vs;
      switch (f.control) {
        case input::kPadA:  // cross
          draw->AddLine(ImVec2(f.x - g, f.y - g), ImVec2(f.x + g, f.y + g), col, w);
          draw->AddLine(ImVec2(f.x - g, f.y + g), ImVec2(f.x + g, f.y - g), col, w);
          break;
        case input::kPadB:  // circle
          draw->AddCircle(ImVec2(f.x, f.y), g, col, 24, w);
          break;
        case input::kPadX:  // square
          draw->AddRect(ImVec2(f.x - g * 0.9f, f.y - g * 0.9f), ImVec2(f.x + g * 0.9f, f.y + g * 0.9f),
                        col, 0, 0, w);
          break;
        default:  // triangle
          draw->AddTriangle(ImVec2(f.x, f.y - g), ImVec2(f.x - g * 1.1f, f.y + g * 0.8f),
                            ImVec2(f.x + g * 1.1f, f.y + g * 0.8f), col, w);
          break;
      }
    }
  }
  ImGui::PopFont();
  ImGui::Spacing();
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Buttons light up as the game sees them, after remapping; shaded circles are "
                   "the stick deadzones."));
  ImGui::PopTextWrapPos();
  // Deadzones and vibration, next to the live view.
  ImGui::Spacing();
  const float label_w = StackedColumn(220 * scale, 400 * scale);
  auto deadzone = [&](const char* label, const char* flag, double* value) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    LabelGap(label_w);
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    float percent = float(*value * 100.0);
    ImGui::BeginDisabled(SetElsewhere(flag));
    ImGui::PushID(flag);
    if (ImGui::SliderFloat("##deadzone", &percent, 0.0f, 50.0f, "%.0f%%")) {
      *value = std::round(percent) / 100.0;
      SetIfUnset(flag, std::to_string(*value));
      SaveSettings();
    }
    ImGui::PopID();
    ImGui::EndDisabled();
    LockedNote(flag);
  };
  deadzone(T("Left stick deadzone"), "left_stick_deadzone_percentage", &settings_.deadzone_left);
  deadzone(T("Right stick deadzone"), "right_stick_deadzone_percentage", &settings_.deadzone_right);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Vibration"));
  LabelGap(label_w);
  // Room for Test beside it.
  ImGui::SetNextItemWidth(std::min(260 * scale, ImGui::GetContentRegionAvail().x -
                                                    ButtonWidth(T("Test")) -
                                                    ImGui::GetStyle().ItemSpacing.x));
  if (ImGui::SliderInt("##vibration", &settings_.vibration, 0, 200,
                       settings_.vibration ? "%d%%" : T("Off"))) {
    input::SetVibrationStrength(settings_.vibration);
    SaveSettings();
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!connected || settings_.vibration == 0);
  if (ImGui::Button(T("Test"))) {
    // Half power at 100%, as a strong rumble from the game; full at 200%.
    const uint16_t speed = uint16_t(std::min(0xFFFF, 0x8000 * settings_.vibration / 100));
    SDL_RumbleGamepad(pad_, speed, speed, 600);
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", T("Vibrates the controller at this strength."));
  }

  ImGui::EndPopup();
  ImGui::PopStyleColor(kDarkColors);
  ImGui::PopStyleVar(2);
  return;
  }

  const float label_w = StackedColumn(220 * scale, 400 * scale);

#if defined(_WIN32)
  // How the game reads controllers (pad_backend, input_backend): SDL reads
  // them all, XInput Xbox ones only. Elsewhere there is only SDL.
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Controller backend"));
  LabelGap(label_w);
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  {
    const char* names[] = {T("Automatic"), "SDL", "XInput"};
    ImGui::BeginDisabled(SetElsewhere("input_backend"));
    if (ImGui::BeginCombo("##pad_backend", names[std::clamp(settings_.pad_backend, 0, 2)])) {
      for (int i = 0; i < 3; ++i) {
        if (ImGui::Selectable(names[i], settings_.pad_backend == i) && settings_.pad_backend != i) {
          settings_.pad_backend = i;
          SaveSettings();
        }
      }
      ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    LockedNote("input_backend");
  }
  ColumnX(label_w);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Automatic and SDL read every controller; XInput reads only Xbox controllers (and those "
                   "that work as one), up to four. Takes effect the next time the game starts."));
  ImGui::PopTextWrapPos();
#endif

  // The in-game menu from the controller (pad_remap.h MenuButton); the
  // keyboard's key is Keyboard > Launcher (in game).
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Menu button"));
  LabelGap(label_w);
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  {
    if (ImGui::BeginCombo("##menu_button", MenuLabel(settings_.menu_button).c_str())) {
      for (const uint16_t preset : input::kMenuPresets) {
        const std::string label = MenuLabel(preset);
        // The trace button's buttons can't open the menu too.
        ImGui::BeginDisabled(preset && preset == settings_.trace_button);
        if (ImGui::Selectable(label.c_str(), settings_.menu_button == preset) &&
            settings_.menu_button != preset) {
          settings_.menu_button = preset;
          input::SetMenuButtons(preset);
          SaveSettings();
        }
        ImGui::EndDisabled();
      }
      ImGui::EndCombo();
    }
  }
  ColumnX(label_w);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Opens the menu in game; other buttons: the Menu row below. Held together, the buttons don't reach the game."));
  ImGui::PopTextWrapPos();

  // Trace the next frame from the controller (Report an issue > Traces):
  // none by default; other buttons: the Trace row below.
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Trace button"));
  LabelGap(label_w);
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  {
    if (ImGui::BeginCombo("##trace_button", MenuLabel(settings_.trace_button).c_str())) {
      // The menu button's choices; the one the menu uses is greyed out.
      for (const uint16_t preset : input::kMenuPresets) {
        const std::string label = MenuLabel(preset);
        ImGui::BeginDisabled(preset && preset == settings_.menu_button);
        if (ImGui::Selectable(label.c_str(), settings_.trace_button == preset) &&
            settings_.trace_button != preset) {
          settings_.trace_button = preset;
          input::SetTraceButtons(preset);
          SaveSettings();
        }
        ImGui::EndDisabled();
      }
      ImGui::EndCombo();
    }
  }
  ColumnX(label_w);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Traces the next frame in game, for bug reports with the picture (Report an issue > Traces); other buttons: the Trace row below."));
  if (settings_.trace_button && settings_.trace_button == settings_.menu_button) {
    ColumnX(label_w);
    ImGui::TextColored(kRestartMark, "%s", T("The same buttons as the menu button: both happen."));
  }
  ImGui::PopTextWrapPos();

  ImGui::Spacing();
  HintText("%s", pad_capture_ >= 0
                                ? T("Press the controller button to use, Esc to cancel.")
                                : T("Click a button to change it, right-click to reset it."));
  const float table_h = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 1.6f;
  // One boxed row a control (as Android's Button remap): its art and name,
  // the controller button it takes, a dot lit while the game sees it held.
  if (ImGui::BeginChild("##pad", ImVec2(0, std::max(table_h, PadTableHeight(scale))),
                        ImGuiChildFlags_NavFlattened)) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 4 * scale));
    for (int t = 0; t < input::kPadControlCount; ++t) {
      ImGui::PushID(t);
      const bool capturing = pad_capture_ == t;
      std::string text = capturing ? std::string(T("Press a button...")) : PadShort(map[t]);
      if (BoxRow("##row", t, ButtonLabel(kPadLabels[t]), text,
                 capturing ? RowTone::kListening : map[t] != t ? RowTone::kNormal : RowTone::kDim,
                 input::PadDown(mapped, t), scale)) {
        pad_capture_ = t;
        // Ignore what is already held (e.g. the button that clicked).
        pad_capture_held_ = 0;
        for (int c = 0; c < input::kPadControlCount; ++c) {
          if (input::PadDown(raw, c)) pad_capture_held_ |= 1u << c;
        }
      }
      if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        SetPadSource(t, t);
        pad_capture_ = -1;
      }
      ImGui::PopID();
    }
    // Menu: the in-game menu's buttons (Menu button above), pressed
    // together; Trace: the buttons that trace the next frame (Report an
    // issue > Traces), none by default.
    auto combo_row = [&](const char* id, const char* name, int capture, uint16_t* buttons,
                         void (*apply)(uint16_t), int art) {
      ImGui::PushID(id);
      const bool capturing = pad_capture_ == capture;
      const std::string text = capturing ? (menu_capture_ ? MenuLabel(menu_capture_) + "..."
                                                          : std::string(T("Press a button...")))
                                         : MenuLabel(*buttons);
      const bool down = *buttons && (uint16_t(raw.buttons) & *buttons) == *buttons;
      if (BoxRow("##row", art, name, text, capturing ? RowTone::kListening : RowTone::kNormal, down,
                 scale)) {
        pad_capture_ = capture;
        menu_capture_ = 0;
        pad_capture_held_ = uint16_t(raw.buttons);  // ignore what is already held
      }
      if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        *buttons = 0;
        apply(0);
        SaveSettings();
        pad_capture_ = -1;
      }
      ImGui::PopID();
    };
    // The Menu row shows the Guide button (the menu's own button); Trace a camera.
    combo_row("menu", T("Menu (in game)"), kCaptureMenu, &settings_.menu_button, input::SetMenuButtons,
              kGuideArt);
    combo_row("trace", T("Trace (in game)"), kCaptureTrace, &settings_.trace_button,
              input::SetTraceButtons, kTraceArt);
    ImGui::PopStyleVar();
  }
  ImGui::EndChild();
  if (ResetButton("pad")) {
    pad_capture_ = -1;
    settings_.pad.clear();
    input::SetPadMap(input::IdentityPadMap());
    settings_.deadzone_left = settings_.deadzone_right = 0;
    settings_.vibration = 100;
    input::SetVibrationStrength(100);
    settings_.turbo = 0;
    input::SetTurboControls(0);
    settings_.menu_button = 0;
    input::SetMenuButtons(0);
    settings_.trace_button = 0;
    input::SetTraceButtons(0);
    SetIfUnset("left_stick_deadzone_percentage", "0");
    SetIfUnset("right_stick_deadzone_percentage", "0");
    SaveSettings();
  }
}

void LauncherDialog::DrawKeyboard(float scale) {
  g_pad_style = &PadStyleFor(settings_.button_prompts == game::kButtonsPs3);
  ImGui::BeginDisabled(SetElsewhere("mnk_mode"));
  if (ImGui::Checkbox(T("Play with the keyboard"), &settings_.keyboard)) {
    capture_flag_.clear();
    SaveSettings();
  }
  ImGui::EndDisabled();
  LockedNote("mnk_mode");

  {
    ImGui::BeginDisabled(!settings_.keyboard);
    // Two modes: their default keys differ (the mouse buttons, the camera).
    // Keys left at the old mode's defaults take the new mode's.
    const bool mouse = FlagValue("mnk_mouse") == "true";
    ImGui::BeginDisabled(SetElsewhere("mnk_mouse"));
    int mode = mouse ? 1 : 0;
    const bool picked = ImGui::RadioButton(T("Keyboard only"), &mode, 0);
    ImGui::SameLine();
    if ((ImGui::RadioButton(T("Keyboard and mouse"), &mode, 1) || picked) && (mode == 1) != mouse) {
      std::vector<const char*> follow;
      for (const BindRow& row : kBindRows) {
        if (FlagValue(row.flag) == BindDefault(row.flag, mouse)) follow.push_back(row.flag);
      }
      SetBind("mnk_mouse", mode == 1 ? "true" : "false");
      for (const char* flag : follow) SetBind(flag, BindDefault(flag, mode == 1));
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!mouse);
    {
      // 100% = the desktop's own mouse speed.
      double value = 1.0;
      try {
        value = std::stod(FlagValue("mnk_sensitivity"));
      } catch (...) {
      }
      int percent = int(std::lround(value * 100.0));
      ImGui::BeginDisabled(SetElsewhere("mnk_sensitivity"));
      ImGui::SetNextItemWidth(260 * scale);
      if (ImGui::SliderInt(T("Mouse sensitivity"), &percent, 10, 400, "%d%%",
                           ImGuiSliderFlags_AlwaysClamp)) {
        SetBind("mnk_sensitivity", percent == 100 ? BindDefault("mnk_sensitivity")
                                                  : std::to_string(percent / 100.0));
      }
      ImGui::EndDisabled();
      bool smooth = FlagValue("mnk_mouse_smoothing") == "true";
      ImGui::BeginDisabled(SetElsewhere("mnk_mouse_smoothing"));
      if (ImGui::Checkbox(T("Smooth the mouse"), &smooth)) {
        SetBind("mnk_mouse_smoothing", smooth ? "true" : "false");
      }
      ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    LockedNote("mnk_mouse");
    {
      // The controls (keyboard and mouse): PC ones, with keys of their own
      // for fights, the rail shooters and QTEs, or the pad's buttons
      // (input/control_scheme.h).
      int scheme = FlagValue("mnk_scheme") == "pc" ? 1 : 0;
      ImGui::BeginDisabled(!mouse || SetElsewhere("mnk_scheme"));
      bool picked = ImGui::RadioButton(T("PC controls"), &scheme, 1);
      ImGui::SameLine();
      picked |= ImGui::RadioButton(T("Console buttons"), &scheme, 0);
      if (picked && (scheme == 1) != (FlagValue("mnk_scheme") == "pc")) {
        SetBind("mnk_scheme", scheme == 1 ? "pc" : "console");
        capture_flag_.clear();
      }
      ImGui::EndDisabled();
      LockedNote("mnk_scheme");
    }
    ImGui::EndDisabled();
    const bool pc = settings_.keyboard && mouse && FlagValue("mnk_scheme") == "pc";
    if (pc) {
      ImGui::Spacing();
      const char* const names[input::kSectionCount] = {T("Fights"), T("Rail shooters"), T("QTEs")};
      for (int s = 0; s < input::kSectionCount; ++s) {
        if (s) ImGui::SameLine();
        if (ImGui::RadioButton(names[s], &keyboard_section_, s)) capture_flag_.clear();
      }
      static const char* const kHints[input::kSectionCount] = {
          "The mouse turns the camera; its buttons attack.",
          "The mouse moves the aim, as the left stick (WASD) does.",
          "The fights' buttons; WASD move the left stick; the mouse turns the camera."};
      HintText("%s", T(kHints[std::clamp(keyboard_section_, 0, input::kSectionCount - 1)]));
      if (keyboard_section_ == int(input::Section::kQte)) {
        // How mash prompts and stick rotations are played (input/keyboard_mouse.cpp).
        auto choice = [&](const char* label, const char* flag, const char* first, const char* first_name,
                          const char* second, const char* second_name) {
          ImGui::PushID(flag);
          ImGui::BeginDisabled(SetElsewhere(flag));
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(T(label));
          ImGui::SameLine(200 * scale);
          int at = FlagValue(flag) == second ? 1 : 0;
          bool picked = ImGui::RadioButton(T(first_name), &at, 0);
          ImGui::SameLine();
          picked |= ImGui::RadioButton(T(second_name), &at, 1);
          if (picked) SetBind(flag, at ? second : first);
          ImGui::EndDisabled();
          ImGui::PopID();
        };
        choice("Mash prompts", "mnk_qte_mash", "wasd", "WASD", "button", "Their key");
        choice("Stick rotations", "mnk_qte_rotate", "wasd", "WASD", "mouse", "The mouse");
      }
    }

    ImGui::Spacing();
    HintText("%s", capture_flag_.empty()
                                  ? T("Click a key to change it, right-click to clear it.")
                                  : T("Press the new key (combos like Shift+Up work), Esc to cancel."));
    const float list_h =
        ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 1.6f;
    // One boxed row a button, as the Controller tab's (BoxRow): its art and
    // name at the left, its key and alternate key at the right.
    const float row_pad = 12 * scale, slot_gap = 8 * scale;
    auto slot_w = [&](float w) { return std::clamp((w - 300 * scale) * 0.5f, 120 * scale, 240 * scale); };
    auto slot_x = [&](float left, float w, int slot) {
      return left + w - row_pad - (2 - slot) * slot_w(w) - (1 - slot) * slot_gap;
    };
    {
      // The columns' names, over the list (its scrollbar always there, so they line up).
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float w = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
      ImDrawList* draw = ImGui::GetWindowDrawList();
      draw->AddText(ImVec2(p.x + row_pad, p.y), U32(kPanelTextDim), T("Button"));
      draw->AddText(ImVec2(slot_x(p.x, w, 0), p.y), U32(kPanelTextDim), T("Key"));
      draw->AddText(ImVec2(slot_x(p.x, w, 1), p.y), U32(kPanelTextDim), T("Alternate"));
      ImGui::Dummy(ImVec2(w, ImGui::GetTextLineHeight()));
    }
    if (ImGui::BeginChild("##binds", ImVec2(0, std::max(list_h - ImGui::GetTextLineHeightWithSpacing(),
                                                         PadTableHeight(scale))),
                          ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 4 * scale));
      auto bind_row = [&](const BindRow& row, bool enabled, int slots) {
        ImGui::PushID(row.flag);
        const bool locked = SetElsewhere(row.flag) || !enabled;
        ImGui::BeginDisabled(locked);
        const float h = std::max(44 * scale, ImGui::GetFrameHeight() + 12 * scale);
        const float w = ImGui::GetContentRegionAvail().x;
        const ImVec2 p = ImGui::GetCursorScreenPos(), end(p.x + w, p.y + h);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(p, end, ImGui::GetColorU32(kField));
        ImVec4 edge = kPanelText;
        edge.w = 0.2f;
        draw->AddRect(p, end, ImGui::GetColorU32(edge));
        const float side = h - 10 * scale;
        float x = p.x + row_pad;
        if (row.control >= 0) DrawRowArt(row.control, ImVec2(x, p.y + (h - side) * 0.5f), side, scale);
        x += side + 12 * scale;
        draw->PushClipRect(ImVec2(x, p.y), ImVec2(slot_x(p.x, w, 0) - slot_gap, end.y), true);
        draw->AddText(ImVec2(x, p.y + (h - ImGui::GetTextLineHeight()) * 0.5f), ImGui::GetColorU32(kPanelText),
                      ButtonLabel(row.label));
        draw->PopClipRect();
        auto keys = SplitKeys(FlagValue(row.flag));
        keys.resize(std::max<size_t>(keys.size(), 2));
        // The keys: darker than the row, so each reads as a button of its own.
        ImGui::PushStyleColor(ImGuiCol_Button, kPanelBand);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kFieldHover);
        for (int slot = 0; slot < slots; ++slot) {
          ImGui::PushID(slot);
          const bool capturing = capture_flag_ == row.flag && capture_slot_ == slot;
          std::string text = capturing ? std::string(T("Press a key..."))
                             : keys[slot].empty() ? std::string("-")
                                                  : keys[slot];
          if (slot == 1 && keys.size() > 2) {
            for (size_t i = 2; i < keys.size(); ++i) {
              if (!keys[i].empty()) text += ", " + keys[i];
            }
          }
          ImGui::SetCursorScreenPos(ImVec2(slot_x(p.x, w, slot), p.y + 6 * scale));
          if (capturing) ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
          if (KeysButton("##key", capturing ? std::string() : keys[slot], text, scale,
                         ImVec2(slot_w(w), h - 12 * scale))) {
            capture_flag_ = row.flag;
            capture_slot_ = slot;
          }
          if (capturing) ImGui::PopStyleColor();
          if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            keys[slot].clear();
            if (slot == 1) keys.resize(2);
            SetBind(row.flag, JoinKeys(keys));
            capture_flag_.clear();
          }
          if (SetElsewhere(row.flag) && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", T("Set by the command line or config file"));
          }
          ImGui::PopID();
        }
        ImGui::PopStyleColor(2);
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(w, h));
        ImGui::EndDisabled();
        ImGui::PopID();
      };
      if (pc) {
        for (const BindRow& row : PcBindRows(keyboard_section_)) bind_row(row, settings_.keyboard, 2);
      } else {
        for (const BindRow& row : kBindRows) bind_row(row, settings_.keyboard, 2);
      }
      // The overlays' keys work with a controller too.
      ImGui::Spacing();
      ImGui::PushFont(HeadingFont(), 18.0f * scale);
      ImGui::TextUnformatted(T("Overlays"));
      ImGui::PopFont();
      for (const BindRow& row : kOverlayRows) bind_row(row, true, 1);
      ImGui::PopStyleVar();
    }
    ImGui::EndChild();
  }
  if (ResetButton("keys")) {
    SetBind("mnk_mouse", BindDefault("mnk_mouse"));
    SetBind("mnk_sensitivity", BindDefault("mnk_sensitivity"));
    SetBind("mnk_mouse_smoothing", BindDefault("mnk_mouse_smoothing"));
    SetBind("mnk_scheme", BindDefault("mnk_scheme"));
    SetBind("mnk_qte_mash", BindDefault("mnk_qte_mash"));
    SetBind("mnk_qte_rotate", BindDefault("mnk_qte_rotate"));
    for (const BindRow& row : kBindRows) SetBind(row.flag, BindDefault(row.flag));
    for (int s = 0; s < input::kSectionCount; ++s) {
      for (const BindRow& row : PcBindRows(s)) SetBind(row.flag, BindDefault(row.flag));
    }
    for (const BindRow& row : kOverlayRows) SetBind(row.flag, BindDefault(row.flag));
    settings_.keyboard = false;
    capture_flag_.clear();
    SaveSettings();
  }
  ImGui::SameLine();
  if (FlagValue("bind_console").empty()) {
    HintText(T("In game: %s trace a frame, %s achievements."), FlagValue("bind_trace").c_str(),
             FlagValue("bind_achievements").c_str());
  } else {
    HintText(T("In game: %s trace a frame, %s achievements, %s console."),
             FlagValue("bind_trace").c_str(), FlagValue("bind_achievements").c_str(),
             FlagValue("bind_console").c_str());
  }
}

void LauncherDialog::ShowAchievements() {
  page_ = Page::kAchievements;
  capture_flag_.clear();
  pad_capture_ = -1;
  ClosePad();
  confirm_.clear();
  drawer_open_ = false;
  achievements_loaded_ = false;  // unlocks since the list was read
  saves_scanned_ = false;        // and the saves to choose from
}

void LauncherDialog::DrawAchievements(float scale) {
  if (!saves_scanned_) ScanSaves();
  // Several saves: whose unlocks (the one in use, or one waiting in the list).
  if (slots_.size() > 1) {
    if (SlotCombo("##achievements_slot", &achievements_slot_, false)) achievements_loaded_ = false;
    ImGui::Spacing();
  }
  if (!achievements_loaded_) LoadAchievements();
  if (achievements_.empty()) {
    if (asset_job_.running) {
      ImGui::TextUnformatted(T("Reading the achievement list from the game..."));
    } else if (!GameDataValid()) {
      ImGui::TextWrapped("%s", T("Set the game folder in Game data > Folders to see the achievement list."));
    } else {
      std::lock_guard<std::mutex> lock(asset_job_.mutex);
      ImGui::TextWrapped(T("Could not read the achievement list%s%s."),
                         asset_job_.error.empty() ? "" : ": ", asset_job_.error.c_str());
    }
    return;
  }
  int unlocked = 0;
  for (const auto& a : achievements_) {
    if (a.unlocked_filetime) ++unlocked;
  }
  const int count = int(achievements_.size());
  const float fraction = float(unlocked) / float(count);
  const ImGuiStyle& style = ImGui::GetStyle();

  // The count, then the view and the filter: on the right of the same line
  // when they fit, else on a line of their own.
  const char* const kFilters[] = {T("All"), T("Unlocked"), T("Locked")};
  const char* const kViews[] = {T("List"), T("Grid")};
  float combo_w = 0;
  for (const char* f : kFilters) combo_w = std::max(combo_w, ImGui::CalcTextSize(f).x);
  combo_w += style.FramePadding.x * 2 + ImGui::GetFrameHeight() + 8 * scale;
  const float view_w = ImGui::CalcTextSize(kViews[0]).x + ImGui::CalcTextSize(kViews[1]).x +
                       style.FramePadding.x * 4 + style.ItemSpacing.x;
  const float controls_w = view_w + style.ItemSpacing.x + combo_w;
  char count_text[32];
  std::snprintf(count_text, sizeof(count_text), "%d / %d", unlocked, count);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(count_text);
  const float width = ImGui::GetContentRegionAvail().x;
  if (ImGui::CalcTextSize(count_text).x + 24 * scale + controls_w <= width) {
    ImGui::SameLine(ImGui::GetCursorPosX() + width - controls_w);
  }
  for (int v = 0; v < 2; ++v) {
    const bool selected = settings_.achievements_grid == (v == 1);
    if (selected) ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    if (selected) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.96f, 0.93f, 1.0f));
    ImGui::PushID(v);
    if (ImGui::Button(kViews[v]) && !selected) {
      settings_.achievements_grid = v == 1;
      SaveSettings();
    }
    ImGui::PopID();
    if (selected) ImGui::PopStyleColor(2);
    ImGui::SameLine();
  }
  ImGui::SetNextItemWidth(combo_w);
  if (ImGui::BeginCombo("##filter", kFilters[achievement_filter_])) {
    for (int i = 0; i < 3; ++i) {
      if (ImGui::Selectable(kFilters[i], achievement_filter_ == i)) achievement_filter_ = i;
    }
    ImGui::EndCombo();
  }
  char percent[16];
  std::snprintf(percent, sizeof(percent), "%d%%", int(fraction * 100.0f + 0.5f));
  ProgressBarText(fraction, 22 * scale, percent);
  ImGui::Spacing();

  auto date_of = [](const Achievement& a) {
    std::string text;
    if (a.unlocked_filetime > 1) {
      // FILETIME: 100 ns ticks since 1601.
      const std::time_t t = std::time_t(a.unlocked_filetime / 10000000ull - 11644473600ull);
      char date[32];
      const std::tm tm = platform::LocalTime(t);
      std::strftime(date, sizeof(date), "%Y-%m-%d", &tm);
      text = date;
    }
    return text;
  };
  auto icon_tint = [](bool is_unlocked) {
    return is_unlocked ? ImVec4(1, 1, 1, 1) : ImVec4(0.45f, 0.42f, 0.40f, 0.55f);
  };
  auto shown = [&](const Achievement& a) {
    const bool is_unlocked = a.unlocked_filetime != 0;
    return !((achievement_filter_ == 1 && !is_unlocked) || (achievement_filter_ == 2 && is_unlocked));
  };
  auto description_of = [](const Achievement& a) -> const std::string& {
    return a.unlocked_filetime ? a.description : a.locked_description;
  };
  const ImVec4 locked_card(1.0f, 0.97f, 0.88f, 0.08f);
  const float name_size = 20.0f * scale;
  // Wrapped heights, for laying rows and cards out before drawing them.
  auto name_height = [&](const std::string& name, float wrap) {
    ImGui::PushFont(font_, name_size);
    const float h = ImGui::CalcTextSize(name.c_str(), nullptr, false, std::max(wrap, 1.0f)).y;
    ImGui::PopFont();
    return h;
  };
  auto text_height = [](const std::string& text, float wrap) {
    return ImGui::CalcTextSize(text.c_str(), nullptr, false, std::max(wrap, 1.0f)).y;
  };
  auto draw_icon = [&](const Achievement& a, ImVec2 at, float size) {
    if (!a.icon.texture) return;
    ImGui::GetWindowDrawList()->AddImage(
        reinterpret_cast<ImTextureID>(a.icon.texture.get()), at, ImVec2(at.x + size, at.y + size),
        ImVec2(0, 0), ImVec2(1, 1), U32(icon_tint(a.unlocked_filetime != 0)));
  };
  auto draw_text = [&](ImVec2 at, const std::string& text, float wrap, const ImVec4& color,
                       float size) {
    // wrap 0: one line.
    ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), size, at, U32(color), text.c_str(),
                                        nullptr, wrap > 0 ? std::max(wrap, 1.0f) : 0.0f);
  };
  auto draw_name = [&](ImVec2 at, const std::string& name, float wrap, bool is_unlocked) {
    ImGui::PushFont(font_, name_size);
    draw_text(at, name, wrap, is_unlocked ? kPanelText : kPanelTextDim, name_size);
    ImGui::PopFont();
  };
  const float body_size = ImGui::GetFontSize();
  const float line = ImGui::GetTextLineHeight();
  const ImVec4 kHintText = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);

  if (ImGui::BeginChild("##achievements", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) {
    const float avail = ImGui::GetContentRegionAvail().x - 6 * scale;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (!settings_.achievements_grid) {
      // List: icon left; name, description; the date right of the name, or
      // under the description when the row is narrow. Smaller icons on a
      // narrow page.
      const bool narrow = avail < 560 * scale;
      const float icon = (narrow ? 52 : 72) * scale, pad = (narrow ? 8 : 10) * scale;
      const float gap = (narrow ? 10 : 14) * scale;
      const float text_x = pad + icon + gap;
      const float text_w = std::max(avail - text_x - pad, 40 * scale);
      for (const auto& a : achievements_) {
        if (!shown(a)) continue;
        const bool is_unlocked = a.unlocked_filetime != 0;
        const std::string date = date_of(a);
        const float date_w = date.empty() ? 0 : ImGui::CalcTextSize(date.c_str()).x;
        // The date beside the name when the name keeps at least half the row.
        const bool date_beside = !date.empty() && date_w + 12 * scale <= text_w * 0.5f;
        const float name_w = date_beside ? text_w - date_w - 12 * scale : text_w;
        const float name_h = name_height(a.name, name_w);
        const float desc_h = text_height(description_of(a), text_w);
        float text_h = 2 * scale + name_h + 2 * scale + desc_h;
        if (!date.empty() && !date_beside) text_h += 2 * scale + line;
        const float row_h = std::max(icon, text_h) + 2 * pad;
        const ImVec2 row = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(avail, row_h));
        if (ImGui::IsItemVisible()) {
          draw->AddRectFilled(row, ImVec2(row.x + avail, row.y + row_h),
                              U32(is_unlocked ? kUnlockedRow : locked_card), 4 * scale);
          draw_icon(a, ImVec2(row.x + pad, row.y + pad), icon);
          float y = row.y + pad + 2 * scale;
          const float x = row.x + text_x;
          draw_name(ImVec2(x, y), a.name, name_w, is_unlocked);
          if (date_beside) {
            draw_text(ImVec2(row.x + avail - pad - date_w, y + (name_size - line) * 0.5f), date, 0,
                      kHintText, body_size);
          }
          y += name_h + 2 * scale;
          draw_text(ImVec2(x, y), description_of(a), text_w,
                    is_unlocked ? kPanelText : kPanelTextDim, body_size);
          y += desc_h + 2 * scale;
          if (!date.empty() && !date_beside) draw_text(ImVec2(x, y), date, 0, kHintText, body_size);
        }
        ImGui::Dummy(ImVec2(0, 8 * scale - style.ItemSpacing.y));
      }
    } else {
      // Grid: icon on top; name, description, date below. As many columns
      // as fit; each row as tall as its tallest card.
      const float gap = 12 * scale, pad = 12 * scale;
      const int columns = std::max(1, int((avail + gap) / (220 * scale + gap)));
      const float card_w = std::floor((avail - gap * (columns - 1)) / columns);
      const float inner_w = card_w - 2 * pad;
      const float icon = std::min(96 * scale, inner_w);
      std::vector<const Achievement*> list;
      for (const auto& a : achievements_) {
        if (shown(a)) list.push_back(&a);
      }
      for (size_t first = 0; first < list.size(); first += size_t(columns)) {
        const size_t last = std::min(list.size(), first + size_t(columns));
        float card_h = 0;
        for (size_t i = first; i < last; ++i) {
          const Achievement& a = *list[i];
          float h = pad + icon + 8 * scale + name_height(a.name, inner_w) + 4 * scale +
                    text_height(description_of(a), inner_w) + pad;
          if (a.unlocked_filetime > 1) h += 6 * scale + line;
          card_h = std::max(card_h, h);
        }
        const ImVec2 row = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(avail, card_h));
        if (ImGui::IsItemVisible()) {
          for (size_t i = first; i < last; ++i) {
            const Achievement& a = *list[i];
            const bool is_unlocked = a.unlocked_filetime != 0;
            const ImVec2 card(row.x + float(i - first) * (card_w + gap), row.y);
            draw->AddRectFilled(card, ImVec2(card.x + card_w, card.y + card_h),
                                U32(is_unlocked ? kUnlockedRow : locked_card), 4 * scale);
            draw_icon(a, ImVec2(card.x + (card_w - icon) * 0.5f, card.y + pad), icon);
            float y = card.y + pad + icon + 8 * scale;
            draw_name(ImVec2(card.x + pad, y), a.name, inner_w, is_unlocked);
            y += name_height(a.name, inner_w) + 4 * scale;
            draw_text(ImVec2(card.x + pad, y), description_of(a), inner_w,
                      is_unlocked ? kPanelText : kPanelTextDim, body_size);
            const std::string date = date_of(a);
            if (!date.empty()) {
              draw_text(ImVec2(card.x + pad, card.y + card_h - pad - line), date, 0, kHintText,
                        body_size);
            }
          }
        }
        ImGui::Dummy(ImVec2(0, gap - style.ItemSpacing.y));
      }
    }
    // Under the list: lock them all again (the save's progress stays). Not
    // while the game runs: it keeps its unlocks and would write them back.
    if (unlocked) {
      ImGui::Spacing();
      ImGui::BeginDisabled(game_.Running() || OverGame());
      // The confirmation opens over the whole launcher (Draw), out of the
      // panel's colors.
      if (ImGui::Button(T("Reset achievements..."))) reset_achievements_request_ = true;
      ImGui::EndDisabled();
      ImGui::PushTextWrapPos(0);
      HintText("%s", game_.Running() || OverGame()
                         ? T("Quit the game first to reset the achievements.")
                         : T("Locks them all again, to earn again in game. The save, its "
                             "progress and the game's own achievements stay."));
      ImGui::PopTextWrapPos();
    }
  }
  ImGui::EndChild();
}

void LauncherDialog::DrawGameFolder(float label_w, float scale) {
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };
  const bool extracting = iso_extract_.state == IsoExtract::kRunning;
  label(T("Game folder"));
  const char* browse = T("Browse...");
  const char* disc = T("Disc image...");
  // The path has the line; its buttons go under it.
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::BeginDisabled(extracting || SetElsewhere("game_data_root"));
  const bool typed_game = ImGui::InputTextWithHint("##game", T("extracted game folder, or an .iso"),
                                                   game_data_buffer_, sizeof(game_data_buffer_));
  if (ImGui::Button(browse)) Pick(PickFor::kGame);
  ImGui::SameLine();
  if (ImGui::Button(disc)) Pick(PickFor::kDiscImage);
  if (typed_game) {
    const std::filesystem::path typed = game_data_buffer_;
    if (IsDiscImage(typed)) {
      UseDroppedPath(typed);
    } else {
      settings_.game_data = game_data_buffer_;
      message_.clear();
      SaveSettings();
    }
  }
  ImGui::EndDisabled();
  LockedNote("game_data_root", label_w > 0 ? label_w : -1);
  ColumnX(label_w);
  if (GameDataValid()) {
    ImGui::TextColored(kGood, "%s", T("default.xex found"));
  } else if (iso_path_.empty()) {
    ImGui::PushTextWrapPos(0);
    HintText("%s", T("Drop the extracted game folder or the disc .iso on this window."));
    ImGui::PopTextWrapPos();
  }

  if (iso_path_.empty()) return;
  // A disc image: extract it to a folder (the game, the shader cache builder
  // and the UI art all read plain files).
  std::error_code ec;
  ImGui::Spacing();
  label(T("Disc image"));
  const auto size = std::filesystem::file_size(iso_path_, ec);
  ImGui::Text("%s (%s)", iso_path_.filename().string().c_str(), ec ? "?" : FormatBytes(size).c_str());
  label(T("Extract to"));
  ImGui::BeginDisabled(extracting);
  {
    const char* browse_to = T("Browse...");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##iso_target", iso_target_buffer_, sizeof(iso_target_buffer_));
    ImGui::PushID("extract_to");
    if (ImGui::Button(browse_to)) Pick(PickFor::kExtractTo);
    ImGui::PopID();
  }
  ImGui::EndDisabled();
  ColumnX(label_w);
  const int state = iso_extract_.state;
  if (state == IsoExtract::kRunning) {
    const uint64_t total = iso_extract_.total_bytes, done = iso_extract_.done_bytes;
    const std::string overlay = FormatBytes(done) + " / " + FormatBytes(total);
    ImGui::ProgressBar(total ? float(double(done) / double(total)) : 0.0f,
                       ImVec2(-90 * scale, 0), overlay.c_str());
    ImGui::SameLine();
    if (ImGui::Button(T("Cancel"), ImVec2(-1, 0))) iso_extract_.cancel = true;
    ColumnX(label_w);
    HintText("%s", iso_extract_.Message().c_str());
  } else {
    ImGui::BeginDisabled(game_.Running());
    const bool extract =
        ImGui::Button(state == IsoExtract::kFailed ? T("Try again") : T("Extract"));
    ImGui::EndDisabled();
    if (extract) {
      iso_extract_.Start(iso_path_, std::filesystem::path(iso_target_buffer_));
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Dismiss"))) iso_path_.clear();
    if (state == IsoExtract::kFailed) {
      ColumnX(label_w);
      HintText("%s%s", T("Failed: "), iso_extract_.Message().c_str());
    }
  }
}

// --- Folder and file dialogs ----------------------------------------------------

void LauncherDialog::Pick(PickFor what) {
  struct Request {
    LauncherDialog* self;
    PickFor what;
    std::string start;  // the folder the dialog opens in
  };
  auto* request = new Request{this, what, {}};
  switch (what) {
    case PickFor::kGame: request->start = settings_.game_data; break;
    case PickFor::kDiscImage: request->start = settings_.game_data; break;
    case PickFor::kFiles: request->start = files_folder_buffer_; break;
    case PickFor::kExtractTo:
      request->start = std::filesystem::path(iso_target_buffer_).parent_path().string();
      break;
    case PickFor::kShaderCache:
    case PickFor::kDlcPackage:
    case PickFor::kDlcFolder:
    case PickFor::kSettingsImport:
    case PickFor::kSaveImport: break;  // the dialog's own default
    case PickFor::kBackupExport:
      if (const char* docs = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS)) {
        request->start = (std::filesystem::path(docs) / "asura_wrath_backup.zip").string();
      }
      break;
  }
  std::error_code ec;
  if (what != PickFor::kBackupExport && !request->start.empty() &&
      !std::filesystem::is_directory(request->start, ec)) {
    request->start = std::filesystem::path(request->start).parent_path().string();
  }
  const char* start = request->start.empty() ? nullptr : request->start.c_str();
  auto done = [](void* userdata, const char* const* files, int) {
    std::unique_ptr<Request> r(static_cast<Request*>(userdata));
    std::lock_guard<std::mutex> lock(r->self->picked_mutex_);
    r->self->picked_ready_ = true;
    r->self->picked_for_ = r->what;
    // nullptr: the dialog failed; an empty list: it was cancelled.
    r->self->picked_path_ = files && files[0] ? std::filesystem::path(files[0]) : std::filesystem::path();
    r->self->picked_error_ = files ? std::string() : std::string(SDL_GetError());
  };
  if (what == PickFor::kDiscImage) {
    static const SDL_DialogFileFilter kFilters[] = {{"Disc image (.iso)", "iso"}};
    SDL_ShowOpenFileDialog(done, request, nullptr, kFilters, 1, start, false);
  } else if (what == PickFor::kDlcPackage) {
    SDL_ShowOpenFileDialog(done, request, nullptr, nullptr, 0, start, false);
  } else if (what == PickFor::kBackupExport) {
    static const SDL_DialogFileFilter kFilters[] = {{"Backup (.zip)", "zip"}};
    SDL_ShowSaveFileDialog(done, request, nullptr, kFilters, 1, start);
  } else if (what == PickFor::kSettingsImport) {
    static const SDL_DialogFileFilter kFilters[] = {{"Backup or launcher settings (.zip, .cfg)", "zip;cfg"}};
    SDL_ShowOpenFileDialog(done, request, nullptr, kFilters, 1, start, false);
  } else if (what == PickFor::kShaderCache) {
    static const SDL_DialogFileFilter kFilters[] = {{"Shader cache (.mshc)", "mshc"}};
    SDL_ShowOpenFileDialog(done, request, nullptr, kFilters, 1, start, false);
  } else {
    SDL_ShowOpenFolderDialog(done, request, nullptr, start, false);
  }
}

void LauncherDialog::ApplyPicked() {
  PickFor what;
  std::filesystem::path path;
  std::string error;
  {
    std::lock_guard<std::mutex> lock(picked_mutex_);
    if (!picked_ready_) return;
    picked_ready_ = false;
    what = picked_for_;
    path = picked_path_;
    error = picked_error_;
  }
  if (path.empty()) {
    if (!error.empty()) message_ = T("Could not open the dialog: ") + error;
    return;
  }
  std::error_code ec;
  switch (what) {
    case PickFor::kGame:
      if (!std::filesystem::is_regular_file(path / "default.xex", ec)) {
        message_ = T("That folder has no default.xex.");
      } else {
        UseDroppedPath(path);
      }
      break;
    case PickFor::kDiscImage: UseDroppedPath(path); break;
    case PickFor::kFiles: SetFilesFolder(path); break;
    case PickFor::kExtractTo:
      std::snprintf(iso_target_buffer_, sizeof(iso_target_buffer_), "%s",
                    (path / iso_path_.stem()).string().c_str());
      break;
    case PickFor::kShaderCache: ImportShaderCache(path); break;
    case PickFor::kBackupExport: StartBackupExport(path); break;
    case PickFor::kSettingsImport:
      if (IsZipFile(path)) {
        std::string why;
        if (ReadBackupParts(path, &backup_import_present_, &backup_import_sizes_, &why)) {
          backup_import_zip_ = path;
          backup_import_parts_ = backup_import_present_;
          backup_message_.clear();
        } else {
          backup_import_zip_.clear();
          backup_message_ = T("Not a backup: ") + path.filename().string();
        }
      } else {
        backup_import_zip_.clear();
        ImportSettings(path);
      }
      break;
    case PickFor::kSaveImport: ImportSaveFrom(path); break;
    case PickFor::kDlcPackage:
    case PickFor::kDlcFolder:
      if (!InstallDlc(path)) {
        dlc_message_ = T("No downloadable content for this game there: ") + path.filename().string();
      }
      break;
  }
}

void LauncherDialog::ImportSettings(const std::filesystem::path& path) {
  if (game_.Running() || OverGame()) {
    backup_message_ = T("Close the game before importing settings.");
    return;
  }
  // A settings file: its header line, as Serialize writes it (desktop and
  // Android alike).
  {
    std::ifstream in(path);
    std::string first;
    if (!std::getline(in, first) || first.rfind("# Asura's Wrath Recompiled launcher settings", 0) != 0) {
      backup_message_ = T("Not a settings file: ") + path.filename().string();
      return;
    }
  }
  // Over the current settings: what the file lacks stays as it is.
  LauncherSettings imported = settings_;
  if (!imported.Load(path)) {
    backup_message_ = T("Not a settings file: ") + path.filename().string();
    return;
  }
  // This device's own: graphics card and driver, window and screen (a file
  // from another computer or a phone names others). The folders come along
  // when they exist here (a backup of this device, or the same layout).
  auto folder_here = [](const std::string& folder) {
    std::error_code ec;
    return !folder.empty() && std::filesystem::is_directory(std::filesystem::path(folder), ec);
  };
  if (!folder_here(imported.game_data)) imported.game_data = settings_.game_data;
  if (!folder_here(imported.data_folder)) imported.data_folder = settings_.data_folder;
  imported.gpu = settings_.gpu;
  imported.gpu_driver = settings_.gpu_driver;
  imported.window_width = settings_.window_width;
  imported.window_height = settings_.window_height;
  imported.monitor = settings_.monitor;
  imported.fullscreen = settings_.fullscreen;
  imported.exclusive = settings_.exclusive;
  settings_ = imported;
  KeepSettingsBeforeImport(settings_path_);
  SaveSettings();
  started_checked_ = false;  // the launcher running a few seconds with them
  started_at_ = ImGui::GetTime();
  SetLauncherLanguage(settings_.language);
  backup_message_ = T("Settings imported from ") + path.filename().string();
}

void LauncherDialog::NoteSettingsPutBack() {
  message_ = T("The imported settings kept the launcher from starting, so the previous ones are back.");
}

void LauncherDialog::ImportShaderCache(const std::filesystem::path& path) {
  namespace fs = std::filesystem;
  namespace sc = mantra::shader_cache;
  // The game reads the cache, and a build writes it.
  if (game_.Running() || OverGame() || shader_build_.state == ShaderBuild::kRunning) {
    message_ = T("Close the game and wait for the shader build before importing a cache.");
    return;
  }
  sc::CacheHeader header{};
  {
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        std::memcmp(header.magic, sc::kMagic, 4) != 0 || header.version < sc::kMinVersion ||
        header.version > sc::kVersion) {
      message_ = T("Not a shader cache this version can use: ") + path.filename().string();
      return;
    }
  }
  const fs::path cache = ShaderCachePath();
  std::error_code ec;
  if (cache.empty() || fs::equivalent(path, cache, ec)) return;
  fs::create_directories(cache.parent_path(), ec);
  // Through a temporary file, so a failed copy leaves the old cache.
  const fs::path temp = cache.string() + ".import";
  ec.clear();
  if (fs::copy_file(path, temp, fs::copy_options::overwrite_existing, ec)) {
    fs::rename(temp, cache, ec);
  }
  if (ec) {
    fs::remove(temp, ec);
    message_ = T("Could not import the shader cache: ") + ec.message();
    return;
  }
  // A stopped build's progress was for the old cache.
  fs::remove(cache.string() + ".partial", ec);
  shaders_checked_at_ = -10.0;
  play_without_shaders_ = false;
  message_ = T("Imported the shader cache.");
}

// --- Files folder ----------------------------------------------------------------

void LauncherDialog::SetFilesFolder(const std::filesystem::path& folder) {
  // The default: the SDK's user folder.
  const std::filesystem::path fallback = platform::DefaultFilesDir().lexically_normal();
  const std::filesystem::path chosen = folder.empty() ? fallback : folder.lexically_normal();
  settings_.data_folder = chosen == fallback ? "" : chosen.string();
  std::snprintf(files_folder_buffer_, sizeof(files_folder_buffer_), "%s", chosen.string().c_str());
  // At once for this launcher (the saves and shader cache it shows, the game
  // Play starts); its own log stays where it is until the next start.
  platform::SetEnv(platform::kDataDirVariable, chosen.string().c_str());
  // Everything listed from the Files folder: read again from the new one.
  shaders_checked_at_ = -10.0;
  logs_checked_at_ = -10.0;
  traces_checked_at_ = -10.0;
  saves_scanned_ = false;
  achievements_loaded_ = false;
  SaveSettings();
}

void LauncherDialog::DrawFilesFolder(float label_w, float scale) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const bool moving = move_files_.state == MoveFiles::kRunning;
  // Over the game too: its saves and caches are open.
  const bool busy = moving || game_.Running() || OverGame() ||
                    shader_build_.state == ShaderBuild::kRunning ||
                    iso_extract_.state == IsoExtract::kRunning;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Files folder"));
  LabelGap(label_w);
  ImGui::BeginDisabled(busy);
  const char* browse = T("Browse...");
  const char* reset = T("Default");
  // The path has the line; its buttons go under it.
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputText("##files", files_folder_buffer_, sizeof(files_folder_buffer_));
  if (ImGui::IsItemDeactivatedAfterEdit()) SetFilesFolder(fs::path(files_folder_buffer_));
  ImGui::PushID("files");  // the game folder has a Browse... button too
  if (ImGui::Button(browse)) Pick(PickFor::kFiles);
  ImGui::SameLine();
  ImGui::BeginDisabled(settings_.data_folder.empty());
  if (ImGui::Button(reset)) SetFilesFolder({});
  ImGui::EndDisabled();
  ImGui::PopID();
  ImGui::EndDisabled();
  ColumnX(label_w);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Everything the game makes: saves, the shader cache, logs and "
                              "traces. Drop a folder on this window to use it."));
  ImGui::PopTextWrapPos();

  // The files made before the change stay in the previous folder until moved.
  const fs::path now = platform::FilesDir();
  if (move_files_.state == MoveFiles::kDone) {
    message_ = move_files_.Message();
    move_files_.state = MoveFiles::kIdle;
    files_at_start_ = now;
    shaders_checked_at_ = -10.0;
    logs_checked_at_ = -10.0;
    traces_checked_at_ = -10.0;
    saves_scanned_ = false;
    achievements_loaded_ = false;
  }
  if (now == files_at_start_ || MovableFiles(files_at_start_).empty()) {
    return;
  }
  ColumnX(label_w);
  if (moving) {
    HintText(T("Moving %s..."), move_files_.Message().c_str());
    return;
  }
  // One inside the other: moving would put the folder into itself.
  auto inside = [](const fs::path& outer, const fs::path& inner) {
    std::error_code e;
    const fs::path rel = fs::weakly_canonical(inner, e).lexically_relative(fs::weakly_canonical(outer, e));
    return !rel.empty() && *rel.begin() != "..";
  };
  ImGui::PushTextWrapPos(0);
  HintText(T("The previous folder still has files: %s"), files_at_start_.string().c_str());
  ImGui::PopTextWrapPos();
  ColumnX(label_w);
  if (inside(files_at_start_, now) || inside(now, files_at_start_)) {
    HintText("%s", T("One folder is inside the other; move the files yourself."));
    return;
  }
  ImGui::BeginDisabled(busy);
  if (ImGui::Button(T("Move them to the new folder"))) move_files_.Start(files_at_start_, now);
  ImGui::EndDisabled();
  if (move_files_.state == MoveFiles::kFailed) {
    ColumnX(label_w);
    HintText("%s%s", T("Failed: "), move_files_.Message().c_str());
  }
}

bool LauncherDialog::DrawAdvanced(float scale) {
  bool changed = false;
  auto load_rows = [&] {
    env_rows_.clear();
    for (const auto& [name, value] : settings_.env) {
      EnvRow row;
      std::snprintf(row.name, sizeof(row.name), "%s", name.c_str());
      std::snprintf(row.value, sizeof(row.value), "%s", value.c_str());
      env_rows_.push_back(row);
    }
    env_rows_loaded_ = true;
  };
  // Rows typed here go back to the settings (a name the environment can't
  // take, or an empty one, stays a row only; the first of a repeated name wins).
  auto store_rows = [&] {
    std::map<std::string, std::string> env;
    for (const EnvRow& row : env_rows_) {
      if (ValidEnvName(row.name) && !env.count(row.name)) env[row.name] = row.value;
    }
    if (env != settings_.env) {
      settings_.env = std::move(env);
      changed = true;
    }
  };
  if (!env_rows_loaded_) load_rows();

  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(T("Environment variables"));
  ImGui::SameLine(0, 3 * scale);
  ImGui::TextColored(kRestartMark, "*");
  HintText("%s", T("For testing and bug reports. Leave empty unless asked."));
  ImGui::PopTextWrapPos();
  ImGui::Spacing();

  const float name_w = 300 * scale, value_w = 360 * scale;
  int remove = -1;
  for (size_t i = 0; i < env_rows_.size(); ++i) {
    EnvRow& row = env_rows_[i];
    ImGui::PushID(int(i));
    ImGui::SetNextItemWidth(name_w);
    bool edited = ImGui::InputTextWithHint("##name", T("Name"), row.name, sizeof(row.name));
    ImGui::SameLine();
    ImGui::TextUnformatted("=");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(value_w);
    edited |= ImGui::InputTextWithHint("##value", T("Value"), row.value, sizeof(row.value));
    ImGui::SameLine();
    if (ImGui::Button(T("Remove"))) remove = int(i);
    if (row.name[0] && !ValidEnvName(row.name)) {
      HintText("%s", T("Not a valid name: letters, digits and _ only, not starting with a digit."));
    }
    ImGui::PopID();
    if (edited) store_rows();
  }
  if (remove >= 0) {
    env_rows_.erase(env_rows_.begin() + remove);
    store_rows();
  }
  if (ImGui::Button(T("Add a variable"))) env_rows_.emplace_back();

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::TextUnformatted(T("As text"));
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Paste NAME=value lines to add them, or copy the list."));
  ImGui::PopTextWrapPos();
  ImGui::InputTextMultiline("##env_text", env_text_, sizeof(env_text_),
                            ImVec2(name_w + value_w + ImGui::CalcTextSize("=").x +
                                       ImGui::GetStyle().ItemSpacing.x * 2,
                                   120 * scale));
  if (ImGui::Button(T("Paste"))) {
    if (char* clip = SDL_GetClipboardText()) {
      std::snprintf(env_text_, sizeof(env_text_), "%s", clip);
      SDL_free(clip);
    }
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!env_text_[0]);
  if (ImGui::Button(T("Add to the list"))) {
    std::map<std::string, std::string> env = settings_.env;
    const size_t read = ParseEnvText(env_text_, env);
    if (read) {
      settings_.env = std::move(env);
      load_rows();
      changed = true;
      env_text_[0] = 0;
    }
    env_message_ = read ? std::to_string(read) + " " + T("added") : T("No NAME=value lines found");
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(settings_.env.empty());
  if (ImGui::Button(T("Copy the list"))) {
    const std::string text = EnvText(settings_.env);
    std::string error;
    const bool copied = platform::CopyText(text, &error) || SDL_SetClipboardText(text.c_str());
    env_message_ = copied ? T("Copied") : T("Could not copy");
  }
  ImGui::SameLine();
  if (ImGui::Button(T("Remove all"))) {
    settings_.env.clear();
    load_rows();
    changed = true;
  }
  ImGui::EndDisabled();
  if (!env_message_.empty()) {
    ImGui::SameLine();
    HintText("%s", env_message_.c_str());
  }
  return changed;
}

namespace {

const char* BackupPartName(int part) {
  switch (part) {
    case kBackupSettings: return T("Launcher settings");
    case kBackupSaves: return T("Saves");
    case kBackupCache: return T("Cache");
    case kBackupGame: return T("Game");
    default: return T("DLC");
  }
}

const char* BackupPartAbout(int part) {
  switch (part) {
    case kBackupSettings: return T("graphics, controls, language and the rest");
    case kBackupSaves: return T("the save in use and the other save slots");
    case kBackupCache: return T("shader cache, pipelines, UI art");
    case kBackupGame: return T("the game folder");
    default: return T("the installed add-ons");
  }
}

std::string BackupSizeText(const BackupSizes& sizes, int part) {
  if (sizes.files[part] == 0) return T("empty");
  if (part == kBackupSettings) return FormatBytes(sizes.bytes[part]);
  return FormatBytes(sizes.bytes[part]) + ", " + std::to_string(sizes.files[part]) + " " +
         T("files");
}

uint64_t BackupTotal(const BackupSizes& sizes, const BackupParts& parts) {
  uint64_t total = 0;
  for (int part = 0; part < kBackupParts; ++part) {
    if (parts.on[part]) total += sizes.bytes[part];
  }
  return total;
}

}  // namespace

void LauncherDialog::BackupMeasure::Join() {
  if (worker.joinable()) worker.join();
}

void LauncherDialog::BackupJob::Join() {
  if (worker.joinable()) worker.join();
}

std::filesystem::path LauncherDialog::BackupGameDir() const {
  std::error_code ec;
  if (!settings_.game_data.empty() && std::filesystem::is_directory(settings_.game_data, ec)) {
    return settings_.game_data;
  }
  return platform::FilesDir() / "game";
}

void LauncherDialog::MeasureBackupParts() {
  if (backup_measure_.running) return;
  backup_measure_.Join();
  backup_measured_ = true;
  backup_measure_.running = true;
  std::error_code ec;
  const std::filesystem::path game =
      std::filesystem::is_directory(settings_.game_data, ec) ? std::filesystem::path(settings_.game_data)
                                                              : std::filesystem::path();
  const size_t settings_size = settings_.Serialize().size();
  backup_measure_.worker = std::thread([this, game, settings_size] {
    const BackupSizes sizes = MeasureBackup(platform::FilesDir(), game, settings_size);
    std::lock_guard<std::mutex> lock(backup_measure_.mutex);
    backup_measure_.sizes = sizes;
    backup_measure_.ready = true;
    backup_measure_.running = false;
  });
}

void LauncherDialog::StartBackupExport(std::filesystem::path path) {
  if (backup_job_.state == BackupJob::kRunning) return;
  if (!path.has_extension()) path += ".zip";
  backup_job_.Join();
  backup_job_.restoring = false;
  backup_job_.parts = backup_parts_;
  backup_job_.zip = path;
  backup_job_.progress.cancel = false;
  backup_job_.progress.done_bytes = 0;
  backup_job_.progress.total_bytes = 0;
  backup_message_.clear();
  std::error_code ec;
  const std::filesystem::path game =
      std::filesystem::is_directory(settings_.game_data, ec) ? std::filesystem::path(settings_.game_data)
                                                              : std::filesystem::path();
  const std::string settings_text = settings_.Serialize();
  backup_job_.state = BackupJob::kRunning;
  backup_job_.worker = std::thread([this, path, game, settings_text] {
    std::string error;
    const bool ok = WriteBackup(path, backup_job_.parts, settings_text, platform::FilesDir(), game,
                                &backup_job_.progress, &error);
    REXLOG_INFO("Backup {}: {}", path.string(), ok ? "written" : error);
    std::lock_guard<std::mutex> lock(backup_job_.mutex);
    backup_job_.message = error;
    backup_job_.state = ok ? BackupJob::kDone : BackupJob::kFailed;
  });
}

void LauncherDialog::StartBackupRestore() {
  if (backup_job_.state == BackupJob::kRunning || backup_import_zip_.empty()) return;
  if (game_.Running() || OverGame()) {
    backup_message_ = T("Close the game before importing settings.");
    return;
  }
  backup_job_.Join();
  backup_job_.restoring = true;
  backup_job_.handled = false;
  backup_job_.parts = backup_import_parts_;
  for (int part = 0; part < kBackupParts; ++part) {
    backup_job_.parts.on[part] = backup_job_.parts.on[part] && backup_import_present_.on[part];
  }
  backup_job_.zip = backup_import_zip_;
  backup_job_.game_dir = BackupGameDir();
  backup_job_.settings_file = platform::FilesDir() / "launcher.cfg.restored";
  backup_job_.progress.cancel = false;
  backup_job_.progress.done_bytes = 0;
  backup_job_.progress.total_bytes = 0;
  backup_message_.clear();
  backup_job_.state = BackupJob::kRunning;
  backup_job_.worker = std::thread([this] {
    std::string error;
    const bool ok = RestoreBackup(backup_job_.zip, backup_job_.parts, platform::FilesDir(),
                                  backup_job_.game_dir, backup_job_.settings_file,
                                  &backup_job_.progress, &error);
    REXLOG_INFO("Backup restore from {}: {}", backup_job_.zip.string(), ok ? "done" : error);
    std::lock_guard<std::mutex> lock(backup_job_.mutex);
    backup_job_.message = error;
    backup_job_.state = ok ? BackupJob::kDone : BackupJob::kFailed;
  });
}

// On the UI thread once a restore ends: the settings merged like an import,
// the game folder pointed at the restored game, the pages read again.
void LauncherDialog::FinishBackupRestore() {
  backup_job_.handled = true;
  std::error_code ec;
  const bool ok = backup_job_.state == BackupJob::kDone;
  if (backup_job_.parts.on[kBackupSettings] &&
      std::filesystem::is_regular_file(backup_job_.settings_file, ec)) {
    if (ok) ImportSettings(backup_job_.settings_file);
    std::filesystem::remove(backup_job_.settings_file, ec);
  }
  if (ok && backup_job_.parts.on[kBackupGame] &&
      std::filesystem::is_regular_file(backup_job_.game_dir / "default.xex", ec) &&
      backup_job_.game_dir != std::filesystem::path(settings_.game_data)) {
    SetGameData(backup_job_.game_dir.string());
  }
  saves_scanned_ = false;
  dlcs_checked_at_ = -10.0;
  backup_measured_ = false;
  if (ok) {
    backup_message_ = T("Backup restored from ") + backup_job_.zip.filename().string();
    backup_import_zip_.clear();
  }
}

void LauncherDialog::DrawBackup(float scale) {
  SubHeading(HeadingFont(), T("Backup"), scale);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Copies settings, saves, cache, game files and add-ons to a .zip, to restore "
                   "later or on another computer. Restoring keeps this device's folders, "
                   "graphics card and window."));
  ImGui::PopTextWrapPos();
  ImGui::Spacing();

  const bool running = backup_job_.state == BackupJob::kRunning;
  if (!running && !backup_measured_) MeasureBackupParts();
  BackupSizes sizes;
  const bool measured = backup_measure_.ready;
  if (measured) {
    std::lock_guard<std::mutex> lock(backup_measure_.mutex);
    sizes = backup_measure_.sizes;
  }
  // Beside the checkmarks, or under them in a narrow window.
  const float size_x = 220 * scale;
  const bool stacked = ImGui::GetContentRegionAvail().x < size_x + 300 * scale;
  const float under_x = ImGui::GetCursorPosX() + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;

  // Each part with what it holds now; the total follows the checkmarks.
  auto part_rows = [&](BackupParts* parts, const BackupSizes& shown, const BackupParts* present,
                       bool known, const char* id) {
    for (int part = 0; part < kBackupParts; ++part) {
      const bool there = !present || present->on[part];
      ImGui::BeginDisabled(running || !there);
      bool on = parts->on[part] && there;
      if (ImGui::Checkbox((std::string(BackupPartName(part)) + "##" + id + std::to_string(part)).c_str(),
                          &on)) {
        parts->on[part] = on;
      }
      ImGui::EndDisabled();
      if (stacked) {
        ImGui::SetCursorPosX(under_x);
      } else {
        ImGui::SameLine(size_x);
      }
      ImGui::PushTextWrapPos(0);
      if (!there) {
        HintText("%s", T("not in this backup"));
      } else if (!known) {
        HintText("%s", T("measuring..."));
      } else {
        HintText("%s  (%s)", BackupSizeText(shown, part).c_str(), BackupPartAbout(part));
      }
      ImGui::PopTextWrapPos();
    }
  };

  part_rows(&backup_parts_, sizes, nullptr, measured, "export");
  bool any_export = false;
  for (int part = 0; part < kBackupParts; ++part) any_export |= backup_parts_.on[part];
  ImGui::AlignTextToFramePadding();
  if (measured) {
    ImGui::Text("%s %s", T("Backup size:"), FormatBytes(BackupTotal(sizes, backup_parts_)).c_str());
  } else {
    ImGui::Text("%s %s", T("Backup size:"), T("measuring..."));
  }
  ImGui::Spacing();
  ImGui::BeginDisabled(running || !any_export);
  // Always a .zip, the settings alone too (Import backup still takes a
  // .cfg from an older version).
  if (ImGui::Button(T("Export backup..."))) Pick(PickFor::kBackupExport);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(running || game_.Running() || OverGame());
  if (ImGui::Button(T("Import backup..."))) Pick(PickFor::kSettingsImport);
  ImGui::EndDisabled();

  if (!backup_import_zip_.empty() && !(running && backup_job_.restoring)) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextUnformatted((T("Restore from ") + backup_import_zip_.filename().string()).c_str());
    part_rows(&backup_import_parts_, backup_import_sizes_, &backup_import_present_, true, "import");
    BackupParts chosen = backup_import_parts_;
    bool any_import = false;
    for (int part = 0; part < kBackupParts; ++part) {
      chosen.on[part] = chosen.on[part] && backup_import_present_.on[part];
      any_import |= chosen.on[part];
    }
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s %s", T("To restore:"), FormatBytes(BackupTotal(backup_import_sizes_, chosen)).c_str());
    ImGui::PushTextWrapPos(0);
    if (chosen.on[kBackupGame]) {
      HintText("%s %s", T("The game files go to"), BackupGameDir().string().c_str());
    }
    HintText("%s", T("Files already there are replaced."));
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(running || !any_import || game_.Running() || OverGame());
    if (ImGui::Button(T("Restore"))) StartBackupRestore();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button((std::string(T("Cancel")) + "##backup_import").c_str())) backup_import_zip_.clear();
  }

  if (running) {
    ImGui::Spacing();
    const uint64_t done = backup_job_.progress.done_bytes, total = backup_job_.progress.total_bytes;
    const std::string label = FormatBytes(done) + " / " + FormatBytes(total);
    ImGui::ProgressBar(total ? float(double(done) / double(total)) : 0.0f, ImVec2(-1, 0), label.c_str());
    std::string current;
    {
      std::lock_guard<std::mutex> lock(backup_job_.progress.mutex);
      current = backup_job_.progress.current;
    }
    HintText("%s %s", backup_job_.restoring ? T("Restoring") : T("Writing"), current.c_str());
    if (ImGui::Button((std::string(T("Cancel")) + "##backup_job").c_str())) backup_job_.progress.cancel = true;
  } else if (backup_job_.state != BackupJob::kIdle) {
    if (backup_job_.restoring && !backup_job_.handled) FinishBackupRestore();
    if (!backup_job_.restoring && backup_message_.empty()) {
      std::lock_guard<std::mutex> lock(backup_job_.mutex);
      if (backup_job_.state == BackupJob::kDone) {
        std::error_code ec;
        backup_message_ = T("Backup written to ") + backup_job_.zip.string() + " (" +
                          FormatBytes(std::filesystem::file_size(backup_job_.zip, ec)) + ")";
      } else {
        backup_message_ = T("Could not write the backup: ") + backup_job_.message;
      }
    } else if (backup_job_.restoring && backup_job_.state == BackupJob::kFailed &&
               backup_message_.empty()) {
      std::lock_guard<std::mutex> lock(backup_job_.mutex);
      backup_message_ = T("Could not restore the backup: ") + backup_job_.message;
    }
    backup_job_.Join();
    backup_job_.state = BackupJob::kIdle;
  }
  if (!backup_message_.empty()) {
    ImGui::PushTextWrapPos(0);
    HintText("%s", backup_message_.c_str());
    ImGui::PopTextWrapPos();
  }
}

void LauncherDialog::DrawSystem(float scale) {
  bool changed = false;
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };

  SubHeading(HeadingFont(), T("Game"), scale);
  // The game loads its language at start: a change applies on Restart (the
  // launcher's own text changes right away).
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Language"));
  ImGui::SameLine(0, 3 * scale);
  ImGui::TextColored(kRestartMark, "*");
  LabelGap(label_w);
  ImGui::SetNextItemWidth(FieldWidth(label_w, 240 * scale));
  struct Language {
    uint32_t id;
    const char* name;  // in that language
  };
  // The languages on the disc (BCGame/CookedXbox360/*_LOC_<lang>.xxx), and
  // the fan translations shipped with the launcher (translation.h), named
  // with who made them. Alphabetical by their own names.
  static constexpr Language kLanguages[] = {
      {3, "Deutsch"},  {1, "English"},  {5, "Español"},
      {4, "Français"}, {6, "Italiano"},
      {kLanguagePortugueseBrazil, "Português (Brasil) - joao13"},
      {kLanguagePortugueseBrazilHand, "Português (Brasil) - tradução própria"},
      {kLanguageRussian, "Русский - void2012"},
      {2, "日本語"}};
  const char* language_name = "English";
  for (const auto& l : kLanguages) {
    if (l.id == settings_.language) language_name = l.name;
  }
  auto set_language = [&](uint32_t id) {
    settings_.language = id;
    SetIfUnset("user_language", std::to_string(GameLanguage(id)));
    SetLauncherLanguage(id);
    changed = true;
  };
  ImGui::BeginDisabled(SetElsewhere("user_language"));
  if (ImGui::BeginCombo("##language", language_name)) {
    for (const auto& l : kLanguages) {
      if (ImGui::Selectable(l.name, l.id == settings_.language)) set_language(l.id);
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  LockedNote("user_language");
  ColumnX(label_w);
  HintText("%s", T("The game's menus and subtitles, the achievements and this launcher."));
  if (IsTranslation(settings_.language)) {
    // Credit where the translation comes from (assets/translations/<tag>/CREDITS.txt).
    ColumnX(label_w);
    ImGui::PushTextWrapPos(0);
    HintText("%s", T(TranslationCredit(settings_.language)));
    ImGui::PopTextWrapPos();
    if (TranslationDir(settings_.language).empty()) {
      ColumnX(label_w);
      ImGui::TextColored(kRestartMark, "%s",
                         T("Not installed: assets/translations is missing next to the launcher."));
    }
  }
  ColumnX(label_w);
  ImGui::TextColored(kRestartMark, "*");
  ImGui::SameLine(0, 6 * scale);
  HintText("%s", T("Takes effect the next time the game starts."));

  // The launcher's look (launcher_theme.h): it changes at once.
  label(T("Theme"));
  ImGui::SetNextItemWidth(FieldWidth(label_w, 240 * scale));
  if (ImGui::BeginCombo("##theme", T(LauncherThemeFor(settings_.theme).Name()))) {
    for (const LauncherTheme* theme : LauncherThemes()) {
      if (ImGui::Selectable(T(theme->Name()), settings_.theme == theme->Id())) {
        settings_.theme = theme->Id();
        changed = true;
      }
    }
    ImGui::EndCombo();
  }

  label(T("Changes in game"));
  changed |= ImGui::Checkbox(T("Apply them as they're made"), &settings_.live_apply);
  ColumnX(label_w);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("Over the running game (Esc), each change shows at once instead of on Resume. "
                   "Those marked * still wait for a restart; Cancel still undoes them."));
  ImGui::PopTextWrapPos();

  if (platform::CanStartSelf()) {
    label(T("At start"));
    changed |= ImGui::Checkbox(T("Start the game directly"), &settings_.skip_launcher);
    ColumnX(label_w);
    ImGui::PushTextWrapPos(0);
    HintText("%s", T("Skips this launcher. Esc in game still opens it, and so does starting "
                     "with --launcher."));
    ImGui::PopTextWrapPos();
  }

  SubHeading(HeadingFont(), T("Achievement pop-ups"), scale);
  label(T("Show achievements"));
  changed |= ImGui::Checkbox("##toasts", &settings_.toasts);
  ImGui::BeginDisabled(!settings_.toasts);
  label(T("Position"));
  {
    const char* positions[] = {T("Top left"), T("Top"),         T("Top right"),
                               T("Left"),     T("Right"),       T("Bottom left"),
                               T("Bottom"),   T("Bottom right")};
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    changed |= ImGui::Combo("##toast_position", &settings_.toast_position, positions, 8);
  }
  label(T("Size"));
  {
    int size = settings_.toast_size;
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    if (ImGui::SliderInt("##toast_size", &size, 50, 250, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
      settings_.toast_size = (size + 5) / 10 * 10;
      changed = true;
    }
  }
  label(T("Duration"));
  {
    float seconds = float(settings_.toast_seconds);
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    if (ImGui::SliderFloat("##seconds", &seconds, 1.0f, 15.0f, T("%.1f s"))) {
      settings_.toast_seconds = std::round(seconds * 2.0f) / 2.0f;
      changed = true;
    }
  }
  ImGui::EndDisabled();
  ColumnX(label_w);
  if (ImGui::Button(T("Show an example"))) {
    SetToastOptions(ToastOptionsFrom(settings_));
    PreviewToast(ToastSample());
  }

  // Only while the game's fonts aren't in use yet: there is nothing to do
  // once they are.
  if (!fonts_at_start_) {
  SubHeading(HeadingFont(), T("Launcher"), scale);
  label(T("Game fonts"));
  if (HaveGameFonts()) {
    ImGui::TextUnformatted(T("Extracted from the game"));
    ImGui::SameLine();
    ImGui::BeginDisabled(game_.Running());
    const bool reopen = on_relaunch_ && ImGui::Button(T("Reopen the launcher to use them"));
    ImGui::EndDisabled();
    if (reopen) {
      SaveSettings();
      on_relaunch_();
    }
  } else if (asset_job_.running) {
    ImGui::TextUnformatted(T("Reading them from the game..."));
  } else {
    HintText("%s", T("Read from the game folder once it is set"));
  }
  }

  // The game folder stays: it is where the game is, not a preference.
  if (ResetButton("settings")) {
    const LauncherSettings defaults;
    settings_.toasts = defaults.toasts;
    settings_.toast_position = defaults.toast_position;
    settings_.toast_size = defaults.toast_size;
    settings_.toast_seconds = defaults.toast_seconds;
    settings_.live_apply = defaults.live_apply;
    settings_.skip_launcher = defaults.skip_launcher;
    changed = true;
    if (!SetElsewhere("user_language")) set_language(1);
  }

  if (changed) {
    SetToastOptions(ToastOptionsFrom(settings_));
    SaveSettings();
    // The achievement names follow the language.
    if (CachedAchievementLanguage() != settings_.language) StartAssetJob();
  }
}

std::string LauncherDialog::SystemReportText() const {
  // In English, for bug reports.
  const BuildInfo& build = GetBuildInfo();
  std::string text = std::string("Asura's Wrath Recompiled ") + build.version + "\n";
  if (!build.commit.empty()) {
    text += "Commit: " + build.commit + " (" + build.branch + ", " + build.commit_date + ")\n";
  }
  text += "Built: " + build.build_date + ", " + build.compiler + "\n";
  for (const auto& [label, value] : SystemInfo()) text += label + ": " + value + "\n";
  for (const GpuInfo& gpu : gpus_) {
    text += "GPU: " + gpu.name;
    if (!gpu.driver.empty()) text += ", " + gpu.driver;
    if (!gpu.vulkan.empty()) text += ", Vulkan " + gpu.vulkan;
    if (!gpu.missing.empty()) text += " (experimental: no " + gpu.missing + ")";
    text += "\n";
  }
  return text;
}

void LauncherDialog::DrawAbout(float scale) {
  const BuildInfo& build = GetBuildInfo();
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  auto row = [&](const char* label, const std::string& value) {
    ImGui::TextUnformatted(label);
    LabelGap(label_w);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopTextWrapPos();
  };

  ImGui::PushFont(HeadingFont(), 26.0f * scale);
  ImGui::TextUnformatted("Asura's Wrath Recompiled");
  ImGui::PopFont();
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("The Xbox 360 game, recompiled to run natively on PC. It needs your "
                              "own copy of the game."));
  ImGui::PopTextWrapPos();
  ImGui::Spacing();

  ImGui::TextUnformatted(T("Repository"));
  LabelGap(label_w);
  // Dark red on the parchment, brighter while hovered.
  ImGui::PushStyleColor(ImGuiCol_TextLink, link_hovered_ ? kAccent : kLink);
  if (ImGui::TextLink(kRepositoryUrl)) OpenFolder(kRepositoryUrl);
  ImGui::PopStyleColor();
  link_hovered_ = ImGui::IsItemHovered();
  if (link_hovered_) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  // The version and commit are in Copy's text (not shown for now).
  row(T("Built"), build.build_date + (build.compiler.empty() ? "" : ", " + build.compiler));

  SubHeading(HeadingFont(), T("This computer"), scale);
  for (const auto& [label, value] : SystemInfo()) row(T(label.c_str()), value);
  for (const GpuInfo& gpu : gpus_) {
    std::string text = gpu.name;
    if (!gpu.driver.empty()) text += ", " + gpu.driver;
    if (!gpu.vulkan.empty()) text += ", Vulkan " + gpu.vulkan;
    row(T("Graphics card"), text);
    if (!gpu.missing.empty()) {
      ImGui::Dummy(ImVec2(0, 0));
      LabelGap(label_w);
      HintText("%s %s", T("Experimental support: no"), gpu.missing.c_str());
    }
  }

  ImGui::Spacing();
  if (ImGui::Button(T("Copy"))) {
    const std::string text = SystemReportText();
    // The OS clipboard directly where the platform layer has one (Windows),
    // else SDL's (X11/Wayland need SDL's window).
    copy_error_.clear();
    bool copied = platform::CopyText(text, &copy_error_);
    if (!copied) {
      copied = SDL_SetClipboardText(text.c_str());
      if (!copied) copy_error_ += std::string("; SDL: ") + SDL_GetError();
    }
    if (!copied) REXLOG_WARN("launcher: could not copy the system info: {}", copy_error_);
    copied_at_ = copied ? ImGui::GetTime() : -2.0;
  }
  ImGui::SameLine();
  if (copied_at_ == -2.0) {
    HintText("%s %s", T("Could not copy."), copy_error_.c_str());
  } else if (ImGui::GetTime() - copied_at_ < 2.0) {
    HintText("%s", T("Copied."));
  } else {
    HintText("%s", T("Copies the above as text, for bug reports."));
  }

  SubHeading(HeadingFont(), T("Notice"), scale);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("This is an unofficial fan project. It is not affiliated with, endorsed "
                              "or sponsored by Capcom or CyberConnect2. Asura's Wrath is a trademark "
                              "of Capcom. No game files are included."));
  HintText("%s", T("Built with the ReXGlue SDK and other open-source software: see the "
                              "README for credits and licenses."));
  ImGui::PopTextWrapPos();
}

void LauncherDialog::DrawSettings(float scale) {
  bool changed = false;
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };

  auto hint = [&](const char* text) {
    ColumnX(label_w);
    ImGui::PushTextWrapPos(0);
    HintText("%s", text);
    ImGui::PopTextWrapPos();
  };
  // "*" after a setting (or one of its choices) that applies only when the
  // game starts; the tab's legend explains it.
  auto restart_label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(0, 3 * scale);
    ImGui::TextColored(kRestartMark, "*");
    LabelGap(label_w);
  };
  auto restart_legend = [&] {
    ImGui::Spacing();
    ImGui::TextColored(kRestartMark, "*");
    ImGui::SameLine(0, 6 * scale);
    ImGui::PushTextWrapPos(0);
    HintText("%s", T("Takes effect the next time the game starts."));
    ImGui::PopTextWrapPos();
  };
  if (!ImGui::BeginTabBar("##settings_tabs")) return;
  auto tab = [&](const char* name, int index) {
    const ImGuiTabItemFlags flags =
        settings_tab_request_ == index ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    page_tabs_.push_back(index);
    if (!ImGui::BeginTabItem(name, nullptr, flags)) return false;
    page_tab_shown_ = index;
    if (settings_tab_request_ < 0 || settings_tab_request_ == index) FocusPanelHere();
    if (settings_tab_request_ == index) settings_tab_request_ = -1;
    ImGui::Spacing();
    // The contents scroll under the tab bar, which stays put.
    ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
    return true;
  };

  if (tab(T("System"), kSettingsSystem)) {
    DrawSystem(scale);
    ImGui::EndChild();  // ##tab_body
    ImGui::EndTabItem();
  }

  if (tab(T("Display"), kSettingsDisplay)) {
  restart_label(T("Graphics card"));
  ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
  const std::string automatic =
      automatic_gpu_ >= 0 ? std::string(T("Automatic")) + " (" + gpus_[automatic_gpu_].name + ")"
                          : std::string(T("Automatic"));
  const std::string current = settings_.gpu >= 0 && size_t(settings_.gpu) < gpus_.size()
                                  ? gpus_[settings_.gpu].name
                                  : automatic;
  ImGui::BeginDisabled(SetElsewhere("vulkan_device"));
  if (ImGui::BeginCombo("##gpu", current.c_str())) {
    if (ImGui::Selectable((automatic + "##auto").c_str(), settings_.gpu < 0)) {
      settings_.gpu = -1;
      changed = true;
    }
    for (size_t i = 0; i < gpus_.size(); ++i) {
      ImGui::PushID(int(i));
      if (ImGui::Selectable(gpus_[i].name.c_str(), settings_.gpu == int(i))) {
        settings_.gpu = int(i);
        changed = true;
      }
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  LockedNote("vulkan_device");
  {
    const int shown = settings_.gpu >= 0 && size_t(settings_.gpu) < gpus_.size() ? settings_.gpu
                                                                                 : automatic_gpu_;
    if (shown >= 0 && size_t(shown) < gpus_.size() && !gpus_[shown].missing.empty()) {
      HintText("%s %s", T("Experimental support: no"), gpus_[shown].missing.c_str());
    }
  }

  restart_label(T("VSync"));
  ImGui::BeginDisabled(SetElsewhere("vulkan_allow_present_mode_immediate"));
  changed |= ImGui::Checkbox("##vsync", &settings_.vsync);
  ImGui::EndDisabled();
  LockedNote("vulkan_allow_present_mode_immediate");

  label(T("Display mode"));
  {
    const std::string exclusive = std::string(T("Fullscreen (exclusive)")) + " *";
    const char* modes[] = {T("Windowed"), T("Borderless fullscreen"), exclusive.c_str()};
    int mode = !settings_.fullscreen ? 0 : settings_.exclusive ? 2 : 1;
    ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
    ImGui::BeginDisabled(SetElsewhere("fullscreen"));
    if (ImGui::Combo("##display_mode", &mode, modes, 3)) {
      settings_.fullscreen = mode != 0;
      settings_.exclusive = mode == 2;
      changed = true;
    }
    ImGui::EndDisabled();
    LockedNote("fullscreen");
  }

  restart_label(T("Monitor"));
  {
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    // Default (name): the primary display, which the game opens on.
    std::string fallback = T("Default");
    if (const char* name = SDL_GetDisplayName(SDL_GetPrimaryDisplay()); name && *name) {
      fallback += std::string(" (") + name + ")";
    }
    std::string current = fallback;
    if (settings_.monitor > 0 && settings_.monitor <= count) {
      if (const char* name = SDL_GetDisplayName(displays[settings_.monitor - 1])) current = name;
    }
    ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
    ImGui::BeginDisabled(SetElsewhere("monitor"));
    if (ImGui::BeginCombo("##monitor", current.c_str())) {
      if (ImGui::Selectable((fallback + "##default").c_str(), settings_.monitor == 0)) {
        settings_.monitor = 0;
        changed = true;
      }
      for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetDisplayName(displays[i]);
        const std::string text = std::to_string(i + 1) + ": " + (name ? name : "?");
        if (ImGui::Selectable(text.c_str(), settings_.monitor == i + 1)) {
          settings_.monitor = i + 1;
          changed = true;
        }
      }
      ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    SDL_free(displays);
  }

  // The monitor's own modes, largest first (windowed: any that fits).
  label(T("Resolution"));
  {
    const std::vector<ScreenSize> sizes = MonitorSizes(settings_.monitor);
    const int w = settings_.window_width > 0 ? settings_.window_width : 1280;
    const int h = settings_.window_height > 0 ? settings_.window_height : 720;
    const bool borderless = settings_.fullscreen && !settings_.exclusive;
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    ImGui::BeginDisabled(borderless || SetElsewhere("window_width"));
    if (ImGui::BeginCombo("##window", SizeLabel(w, h).c_str())) {
      for (const auto& size : sizes) {
        if (ImGui::Selectable(SizeLabel(size.width, size.height).c_str(),
                              size.width == w && size.height == h)) {
          // 1280x720 is the default (0 x 0: the guest video mode).
          const bool is_default = size.width == 1280 && size.height == 720;
          settings_.window_width = is_default ? 0 : size.width;
          settings_.window_height = is_default ? 0 : size.height;
          changed = true;
        }
      }
      ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (!LockedNote("window_width") && borderless) {
      ImGui::SameLine();
      HintText("%s", T("(uses the screen's size)"));
    }
  }

  // mantra's internal resolution, % of the game's 1280x720: one value, or the
  // width and height apart; changes in game apply on Resume.
  label(T("Render resolution"));
  {
    constexpr int kMin = 5, kMax = 400;
    const bool separate = settings_.render_scale_y > 0;
    const auto snap = [=](int value) { return std::clamp((value + 2) / 5 * 5, kMin, kMax); };
    ImGui::BeginDisabled(RenderScaleFromEnvironment());
    // One slider: both axes' % (axis 0), or the width's (1) or height's (2).
    const auto slider = [&](const char* id, int& setting, const char* prefix, int axis) {
      int value = std::clamp(setting, kMin, kMax);
      // A typed size: its pixels (the % is rounded).
      const bool typed = settings_.render_px_w > 0;
      const int width = typed ? settings_.render_px_w : (1280 * value + 50) / 100;
      const int height = typed ? settings_.render_px_h : (720 * value + 50) / 100;
      // Integer scaling: the resolution it moves to, and its multiple.
      int fit_w, fit_h, nx, ny;
      const bool fit = IntegerFit(settings_, fit_w, fit_h, nx, ny);
      std::string format = std::string(prefix) + "%d%%  (";
      if (fit) {
        format += axis == 0   ? std::to_string(fit_w) + " x " + std::to_string(fit_h)
                  : axis == 1 ? std::to_string(fit_w) + " px"
                              : std::to_string(fit_h) + " px";
        // The multiple: "3x", or across x down when they differ ("3x5").
        format += ", " + (axis == 0 && nx != ny ? std::to_string(nx) + "x" + std::to_string(ny)
                                                : std::to_string(axis == 1 ? nx : ny) + "x");
      } else if (axis == 0) {
        format += std::to_string(width) + " x " + std::to_string(height);
        if (value == 100) format += std::string(", ") + T("the game's");
      } else {
        format += std::to_string(axis == 1 ? width : height) + " px";
      }
      format += ")";
      ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
      if (ImGui::SliderInt(id, &value, kMin, kMax, format.c_str(), ImGuiSliderFlags_AlwaysClamp)) {
        setting = snap(value);
        settings_.render_px_w = settings_.render_px_h = 0;  // the %s again
        changed = true;
      }
    };
    if (separate) {
      slider("##render_scale", settings_.render_scale, (std::string(T("Width")) + "  ").c_str(),
             1);
      ColumnX(label_w);
      slider("##render_scale_y", settings_.render_scale_y,
             (std::string(T("Height")) + "  ").c_str(), 2);
    } else {
      slider("##render_scale", settings_.render_scale, "", 0);
    }
    // A size typed in pixels (numbers only): rendered at exactly that size
    // (render_size); the sliders show its % rounded, apart when they differ.
    {
      static int typed_w = 0, typed_h = 0;
      const int pct_y = RenderScaleYPercent(settings_);
      if (!ImGui::IsAnyItemActive() || !typed_w) {
        typed_w = settings_.render_px_w > 0 ? settings_.render_px_w
                                            : (1280 * settings_.render_scale + 50) / 100;
        typed_h = settings_.render_px_h > 0 ? settings_.render_px_h : (720 * pct_y + 50) / 100;
      }
      ColumnX(label_w);
      bool commit = false;
      const float box = 90 * scale;
      ImGui::SetNextItemWidth(box);
      ImGui::InputInt("##render_px_w", &typed_w, 0, 0, ImGuiInputTextFlags_CharsDecimal);
      commit |= ImGui::IsItemDeactivatedAfterEdit();
      ImGui::SameLine();
      ImGui::TextUnformatted("x");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(box);
      ImGui::InputInt("##render_px_h", &typed_h, 0, 0, ImGuiInputTextFlags_CharsDecimal);
      commit |= ImGui::IsItemDeactivatedAfterEdit();
      ImGui::SameLine();
      ImGui::TextUnformatted("px");
      if (commit) {
        typed_w = std::clamp(typed_w, 1280 * kMin / 100, 1280 * kMax / 100);
        typed_h = std::clamp(typed_h, 720 * kMin / 100, 720 * kMax / 100);
        const int px = std::clamp((typed_w * 100 + 640) / 1280, kMin, kMax);
        const int py = std::clamp((typed_h * 100 + 360) / 720, kMin, kMax);
        settings_.render_scale = px;
        settings_.render_scale_y = py != px || typed_w * 720 != typed_h * 1280 ? py : 0;
        const bool exact = typed_w * 100 == 1280 * px && typed_h * 100 == 720 * py;
        settings_.render_px_w = exact ? 0 : typed_w;  // a whole %: kept as one
        settings_.render_px_h = exact ? 0 : typed_h;
        changed = true;
      }
    }
    // Common scales one click away, under the slider (both axes).
    bool first = true;
    for (int pct : {50, 75, 100, 150, 200}) {
      if (first) {
        ColumnX(label_w);
        first = false;
      } else {
        ImGui::SameLine();
      }
      if (ImGui::SmallButton((std::to_string(pct) + "%##rs" + std::to_string(pct)).c_str())) {
        settings_.render_scale = pct;
        if (separate) settings_.render_scale_y = pct;
        settings_.render_px_w = settings_.render_px_h = 0;
        changed = true;
      }
    }
    ColumnX(label_w);
    bool apart = separate;
    if (ImGui::Checkbox(T("Separate width and height"), &apart)) {
      settings_.render_scale_y = apart ? settings_.render_scale : 0;
      settings_.render_px_w = settings_.render_px_h = 0;
      changed = true;
    }
    ImGui::EndDisabled();
    hint(T("Lower is faster (menus and text stay sharp). Above 100% is sharper but slower."));
  }

  // The filter enlarging the picture (below 100% to the game's 1280x720,
  // and the frame to a larger window), and sharpening after it. Both change
  // in game at once. Greyed out when there's nothing to enlarge: 100% or
  // more in a window no larger than the frame.
  {
    bool can_enlarge = RenderScale(settings_) < 1.0 || RenderScaleY(settings_) < 1.0;
    // In game: what the renderer does with the frame it presents (wider than
    // 1280 x scale in widescreen), so the choice is enabled whenever it applies.
    const int enlarges =
        can_enlarge ? -1 : FrameEnlarges(RenderScale(settings_), RenderScaleY(settings_));
    if (enlarges >= 0) {
      can_enlarge = enlarges != 0;
    } else if (!can_enlarge) {
      uint32_t ww = g_window_width.load(), wh = g_window_height.load();
      if ((!ww || !wh) && !settings_.fullscreen) {  // before the game: the windowed size
        ww = settings_.window_width > 0 ? uint32_t(settings_.window_width) : 1280;
        wh = settings_.window_height > 0 ? uint32_t(settings_.window_height) : 720;
      }
      const uint32_t fw = uint32_t(std::lround(1280 * RenderScale(settings_)));
      const uint32_t fh = uint32_t(std::lround(720 * RenderScaleY(settings_)));
      // Unknown (fullscreen before the game): assume a larger screen.
      can_enlarge = !ww || !wh || ww >= fw + fw / 16 || wh >= fh + fh / 16;
    }
    // Integer scaling: whole multiples, nearest texel; the upscaler then
    // isn't used.
    label(T("Integer scaling"));
    if (ImGui::Checkbox(T("Enlarge by whole multiples only"), &settings_.integer_scaling)) {
      changed = true;
    }
    hint(T("Pixel-perfect: the Render resolution moves to the nearest that fills the window by "
           "a whole multiple (50% in 1920 x 1080: 640 x 360, shown 3x), every pixel a sharp "
           "square. Black only around a few leftover pixels. Sharp HUD is off with it, and the "
           "Upscaler isn't used."));
    if (settings_.integer_scaling) can_enlarge = false;
    label(T("Upscaler"));
    ImGui::BeginDisabled(!can_enlarge);
    {
      // Snapdragon GSR (5, made for phones) is offered on Android only;
      // upscaler=sgsr still works here. Listed with NIS after FSR 1.
      const char* labels[] = {T("Off (the game's bilinear)"), T("Nearest"), T("Sharp bilinear"),
                              T("Bicubic"), "AMD FSR 1", "Snapdragon GSR", "NVIDIA NIS"};
      static_assert(IM_ARRAYSIZE(labels) == std::size(kUpscalers));
      const int value = std::clamp(settings_.upscaler, 0, int(std::size(kUpscalers)) - 1);
      ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
      if (ImGui::BeginCombo("##upscaler", labels[value])) {
        for (int i : {0, 1, 2, 3, 4, 6, 5}) {
          if (i == 5 && value != 5) continue;  // SGSR: Android only
          if (ImGui::Selectable(labels[i], i == value)) {
            settings_.upscaler = i;
            changed = true;
          }
        }
        ImGui::EndCombo();
      }
      if (settings_.integer_scaling) {
        hint(T("Not used with Integer scaling."));
      } else {
        hint(can_enlarge
                 ? T("How the smaller picture is enlarged to the window. Nearest keeps square "
                     "pixels; Sharp bilinear keeps them crisp but even; Bicubic is sharper; FSR 1 "
                     "and NIS keep edges sharp.")
                 : T("Nothing to enlarge: the picture is already as large as the window. Lower "
                     "the Render resolution, or use a larger window, to use it."));
      }
    }
    if (settings_.upscaler == 4 || settings_.upscaler == 6) {  // FSR 1, NIS
      label(T("Sharpening"));
      int value = std::clamp(settings_.sharpness, 0, 100);
      ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
      if (ImGui::SliderInt("##sharpness", &value, 0, 100, value ? "%d%%" : T("Off"),
                           ImGuiSliderFlags_AlwaysClamp)) {
        settings_.sharpness = value;
        changed = true;
      }
      hint(settings_.upscaler == 4 ? T("AMD FSR 1 sharpening (RCAS) after the upscaler.")
                                   : T("NVIDIA NIS's own sharpening: 50% is its default."));
    }
    ImGui::EndDisabled();
  }

  restart_label(T("Edges"));
  changed |= ImGui::Checkbox(T("Smooth edges (MSAA)"), &settings_.msaa);
  hint(T("The game's anti-aliasing. Turn it off if outlines show coloured specks (some GPU "
         "drivers), or for a bit more speed."));
  label("");
  changed |= ImGui::Checkbox("FXAA", &settings_.fxaa);
  hint(T("Smooths jagged edges in the finished picture, cheaply: useful at a lower Render "
         "resolution or with Smooth edges off. Softens the picture a little, text included."));

  restart_label(T("Texture resolution"));
  {
    ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
    // Automatic (Full): full size, lowered only for decoded textures (GPUs
    // without BC formats) that don't fit; the GPU's case in parentheses.
    const GpuInfo* gpu = PlayGpu();
    const std::string automatic =
        std::string(T("Automatic")) + " (" +
        (gpu && !gpu->bc_textures ? T("Full, lowered if short of memory") : T("Full")) + ")";
    const char* labels[] = {automatic.c_str(), T("Full"), "1/2", "1/4", "1/8"};
    int value = std::clamp(settings_.texture_resolution, 0, 4);
    ImGui::BeginDisabled(TextureResolutionFromEnvironment() && settings_.texture_resolution == 0);
    if (ImGui::Combo("##texture_resolution", &value, labels, IM_ARRAYSIZE(labels))) {
      settings_.texture_resolution = value;
      changed = true;
    }
    ImGui::EndDisabled();
    hint(T("Lower is blurrier; each step uses a quarter of the memory. Automatic starts at full "
           "and lowers it when textures don't fit in memory (on GPUs that can't read the game's "
           "compressed textures, as on most phones)."));
  }

  label(T("Wide screens"));
  ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
  // Named by the game's screen shape (the monitor in borderless fullscreen,
  // else the chosen resolution): wider than 16:9, Fit fills the height (bars
  // on the sides) and Fill the width (crops the top and bottom); narrower
  // (16:10, 4:3), the other way.
  bool wide = true;
  {
    int w = settings_.window_width > 0 ? settings_.window_width : 1280;
    int h = settings_.window_height > 0 ? settings_.window_height : 720;
    if (settings_.fullscreen && !settings_.exclusive) {
      int count = 0;
      SDL_DisplayID* displays = SDL_GetDisplays(&count);
      const SDL_DisplayID display = settings_.monitor > 0 && settings_.monitor <= count
                                        ? displays[settings_.monitor - 1]
                                        : SDL_GetPrimaryDisplay();
      SDL_free(displays);
      if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display)) {
        w = mode->w;
        h = mode->h;
      }
    }
    wide = w * 9 >= h * 16;
  }
  const std::string fill =
      std::string(wide ? T("Fit width: fills the screen, cropping the top and bottom")
                       : T("Fit height: fills the screen, cropping the sides")) + " *";
  const char* aspect_labels[] = {wide ? T("Fit height: the whole picture, with black bars on the sides")
                                      : T("Fit width: the whole picture, with black bars at the top and bottom"),
                                 fill.c_str(), T("Stretch: fill the screen, distorted"),
                                 T("Widescreen: the game drawn for the screen's shape")};
  int aspect = int(settings_.aspect);
  ImGui::BeginDisabled(SetElsewhere("present_letterbox"));
  if (ImGui::Combo("##aspect", &aspect, aspect_labels, IM_ARRAYSIZE(aspect_labels))) {
    settings_.aspect = AspectMode(aspect);
    changed = true;
  }
  ImGui::EndDisabled();
  LockedNote("present_letterbox");
  hint(T("On screens that aren't 16:9 (ultrawide, 16:10, 4:3), how the game's 16:9 picture "
         "fills the rest."));
  if (settings_.aspect == AspectMode::kWidescreen) {
    hint(T("Shows more on the sides (or top and bottom on screens narrower than 16:9), with the "
           "HUD and menus undistorted. Movies stay 16:9, framed by Movie sides. Follows the "
           "window's shape."));
    label(T("HUD area"));
    ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
    const char* area_labels[] = {T("The whole window"), "4:3", "16:9", "16:10", "21:9", "32:9"};
    if (ImGui::Combo("##hud_area", &settings_.hud_area, area_labels, IM_ARRAYSIZE(area_labels))) {
      changed = true;
    }
    hint(T("How wide the HUD spreads: gauges and prompts near a side keep their distance from "
           "it. Reticles and markers always follow the picture."));
    label(T("Movie sides"));
    ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
    const char* side_labels[] = {
        T("Black: the whole picture"),
        wide ? T("Fill: enlarged, cropping the top and bottom") : T("Fill: enlarged, cropping the sides"),
        T("Stretch: fill the screen, distorted"), T("Blurred: the picture, blurred")};
    if (ImGui::Combo("##movie_sides", &settings_.movie_sides, side_labels, IM_ARRAYSIZE(side_labels))) {
      changed = true;
    }
    hint(T("Pre-rendered movies are 16:9: what fills the rest of the screen around them."));
  }

  restart_legend();
  if (ResetButton("display")) {
    const LauncherSettings defaults;
    settings_.gpu = defaults.gpu;
    settings_.vsync = defaults.vsync;
    settings_.fullscreen = defaults.fullscreen;
    settings_.exclusive = defaults.exclusive;
    settings_.monitor = defaults.monitor;
    settings_.window_width = defaults.window_width;
    settings_.window_height = defaults.window_height;
    settings_.aspect = defaults.aspect;
    settings_.hud_area = defaults.hud_area;
    settings_.movie_sides = defaults.movie_sides;
    settings_.render_scale = defaults.render_scale;
    settings_.render_scale_y = defaults.render_scale_y;
    settings_.render_px_w = defaults.render_px_w;
    settings_.render_px_h = defaults.render_px_h;
    settings_.integer_scaling = defaults.integer_scaling;
    settings_.upscaler = defaults.upscaler;
    settings_.sharpness = defaults.sharpness;
    settings_.msaa = defaults.msaa;
    settings_.fxaa = defaults.fxaa;
    settings_.texture_resolution = defaults.texture_resolution;
    changed = true;
  }
  ImGui::EndChild();  // ##tab_body
  ImGui::EndTabItem();
  }

  // The game's own settings (game/graphics_effects.h), read at start.
  if (tab(T("Graphics"), kSettingsGraphics)) {
  game::GraphicsOptions& graphics = settings_.graphics;
  // A preset sets the levels and effects below; changing one of them makes it Custom.
  {
    restart_label(T("Graphics preset"));
    const int current = game::MatchingGraphicsPreset(graphics);
    const char* name =
        current < 0 ? T("Custom (set below)") : T(game::kGraphicsPresets[current].label);
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    if (ImGui::BeginCombo("##graphics_preset", name)) {
      for (size_t p = 0; p < std::size(game::kGraphicsPresets); ++p) {
        if (ImGui::Selectable(T(game::kGraphicsPresets[p].label), int(p) == current)) {
          game::SetGraphicsPreset(graphics, p);
          changed = true;
        }
      }
      if (current < 0) ImGui::Selectable(T("Custom (set below)"), true);
      ImGui::EndCombo();
    }
    hint(T("Sets the levels and effects below at once; changing any of them makes it Custom."));
  }
  for (size_t q = 0; q < game::kGraphicsQualityCount; ++q) {
    const game::GraphicsQuality& quality = game::kGraphicsQualities[q];
    restart_label(T(quality.label));
    const char* levels[std::size(game::kQualityLabels)];
    const int count = quality.max_level - quality.min_level + 1;
    for (int l = 0; l < count; ++l) levels[l] = T(game::kQualityLabels[quality.min_level + l]);
    int level = graphics.quality[q] - quality.min_level;
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    ImGui::PushID(int(q));
    if (ImGui::Combo("##quality", &level, levels, count)) {
      graphics.quality[q] = uint8_t(quality.min_level + level);
      changed = true;
    }
    ImGui::PopID();
    hint(T(quality.hint));
  }
  ImGui::Spacing();
  restart_label(T("Effects"));
  {
    bool first = true;
    for (size_t e = 0; e < game::kGraphicsEffectCount; ++e) {
      if (!first) ColumnX(label_w);
      first = false;
      bool on = !(graphics.effects_off & (1u << e));
      if (ImGui::Checkbox(T(game::kGraphicsEffects[e].label), &on)) {
        graphics.effects_off =
            on ? graphics.effects_off & ~(1u << e) : graphics.effects_off | (1u << e);
        changed = true;
      }
    }
  }
  hint(T("Turning effects off makes the game lighter, or the picture cleaner."));
  restart_legend();
  if (ResetButton("graphics")) {
    graphics = {};
    changed = true;
  }
  ImGui::EndChild();  // ##tab_body
  ImGui::EndTabItem();
  }



  if (tab(T("Enhancements"), kSettingsEnhancements)) {
  label(T("Frame rate"));
  changed |= ImGui::Checkbox(T("Show it on screen"), &settings_.show_fps);
  ImGui::BeginDisabled(!settings_.show_fps);
  label(T("Corner"));
  {
    const char* corners[] = {T("Top left"), T("Top right"), T("Bottom left"), T("Bottom right")};
    ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
    changed |= ImGui::Combo("##fps_corner", &settings_.fps_corner, corners, 4);
  }
  ImGui::EndDisabled();

  label(T("Frame rate limit"));
  {
    // 30 to 999; the far right is Unlimited (0).
    constexpr int kMin = 30, kMax = 999, kUnlimited = kMax + 1;
    int value = settings_.fps_cap <= 0 ? kUnlimited : std::clamp(settings_.fps_cap, kMin, kMax);
    std::string format;
    if (value == kUnlimited) {
      format = T("Unlimited");
    } else {
      format = "%d fps";
      if (value == 30) format += std::string(" (") + T("the game's") + ")";
    }
    ImGui::SetNextItemWidth(FieldWidth(label_w, 360 * scale));
    if (ImGui::SliderInt("##fps_cap", &value, kMin, kUnlimited, format.c_str(),
                         ImGuiSliderFlags_AlwaysClamp)) {
      settings_.fps_cap = value >= kUnlimited ? 0 : value;
      changed = true;
    }
    // Common rates one click away, on a line of their own under the slider.
    bool first = true, first_button = true;
    for (int cap : {30, 60, 120, 144, 0}) {
      if (first) {
        ColumnX(label_w);
        first = false;
      }
      const std::string text = cap ? std::to_string(cap) : std::string(T("Unlimited"));
      if (!first_button) {
        // On the next line when the window is too narrow for it.
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < ButtonWidth(text.c_str())) {
          ImGui::NewLine();
          ColumnX(label_w);
        }
      }
      first_button = false;
      if (ImGui::SmallButton((text + "##fps" + std::to_string(cap)).c_str())) {
        settings_.fps_cap = cap;
        changed = true;
      }
    }
    hint(T("Above 30 is experimental: parts of the game may run too fast or behave oddly."));
  }


  restart_label(T("Intro"));
  changed |= ImGui::Checkbox(T("Skip the logos at start"), &settings_.skip_intro);
  hint(T("Goes straight to the title screen, without the autosave notice."));

  restart_label(T("Discord"));
  changed |= ImGui::Checkbox(T("Show what I'm playing on Discord"), &settings_.discord_status);
  hint(T("Your Discord status shows the menu or the episode you're in, when the Discord app is "
         "running on this PC."));

  restart_label(T("Cutscenes"));
  changed |= ImGui::Checkbox(T("Remove the black bars"), &settings_.no_letterbox);
  hint(T("In-game cutscenes fill the whole screen, showing what the bars covered. The "
         "pre-rendered movies keep theirs."));
  ColumnX(label_w);
  changed |= ImGui::Checkbox(T("Smooth camera above 30 fps"), &settings_.smooth_cutscenes);
  hint(T("Cutscenes are recorded at 30 fps, so above that their camera judders. This smooths it "
         "and keeps camera cuts sharp."));

  label(T("Field of view"));
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  changed |= ImGui::SliderInt("##fov", &settings_.fov, 50, 200, "%d%%", ImGuiSliderFlags_AlwaysClamp);
  hint(T("How much the camera takes in. 100% is the game's; higher shows more around Asura "
         "(cutscenes included)."));

  label(T("Camera shake"));
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  changed |= ImGui::SliderInt("##camera_shake", &settings_.camera_shake, 0, 100,
                              settings_.camera_shake ? "%d%%" : T("Off"),
                              ImGuiSliderFlags_AlwaysClamp);
  hint(T("How strongly hits, explosions and rumbles shake the camera. 100% is the game's."));

  restart_label(T("HUD"));
  ImGui::BeginDisabled(settings_.integer_scaling);
  changed |= ImGui::Checkbox(T("Sharp HUD at low render scale"), &settings_.native_hud);
  ImGui::EndDisabled();
  hint(settings_.integer_scaling
           ? T("Off with Integer scaling: the HUD gets the same pixels as the rest.")
           : T("Draws the HUD at full resolution when the render scale is below 100%. Off: "
               "harder to read, a bit faster."));

  restart_label(T("Rendering path"));
  ImGui::SetNextItemWidth(FieldWidth(label_w, 260 * scale));
  {
    // Automatic (...): what mantra picks on the game's GPU
    // (rendering_backend_dynamic.cpp).
    const GpuInfo* gpu = PlayGpu();
    std::string automatic = T("Automatic");
    if (gpu) {
      automatic += std::string(" (") +
                   (gpu->dynamic_rendering && !gpu->intel_windows ? T("Dynamic") : T("Classic")) +
                   ")";
    }
    const char* kPaths[] = {automatic.c_str(), T("Classic"), T("Dynamic")};
    const int current = std::clamp(settings_.render_path, 0, 2);
    if (ImGui::BeginCombo("##render_path", kPaths[current])) {
      for (int i = 0; i < 3; ++i) {
        if (ImGui::Selectable(kPaths[i], current == i) && current != i) {
          settings_.render_path = i;
          changed = true;
        }
      }
      ImGui::EndCombo();
    }
  }
  hint(T("Same picture through different Vulkan features, so a driver bug in one may spare the "
         "other. Classic: render passes (every driver). Dynamic: dynamic rendering (Vulkan 1.3). "
         "Automatic: classic on Intel's Windows driver, else dynamic. Crash or wrong picture "
         "right after Play? Try the other."));

  restart_label(T("Movies"));
  changed |= ImGui::Checkbox(T("Decode movies natively"), &settings_.native_video);
  hint(T("Faster than the game's own decoder, with the same picture. Turn it off if movies look "
         "wrong."));

  label(T("Mouse cursor"));
  changed |= ImGui::Checkbox(T("Hide it in game while the mouse isn't moving"),
                             &settings_.hide_cursor);
  label(T("Sound"));
  ImGui::BeginDisabled(SetElsewhere("audio_mute"));
  changed |= ImGui::Checkbox(T("Mute while the game window isn't focused"),
                             &settings_.mute_background);
  ImGui::EndDisabled();
  LockedNote("audio_mute");
  label(T("Background"));
  changed |= ImGui::Checkbox(T("Pause while the game window isn't focused"),
                             &settings_.pause_background);
  hint(T("Saves power: the game, its picture and its sound stop until you come back to the "
         "window."));
  restart_legend();
  if (ResetButton("enhancements")) {
    const LauncherSettings defaults;
    settings_.show_fps = defaults.show_fps;
    settings_.fps_corner = defaults.fps_corner;
    settings_.fps_cap = defaults.fps_cap;
    settings_.skip_intro = defaults.skip_intro;
    settings_.discord_status = defaults.discord_status;
    settings_.no_letterbox = defaults.no_letterbox;
    settings_.smooth_cutscenes = defaults.smooth_cutscenes;
    settings_.native_video = defaults.native_video;
    settings_.native_hud = defaults.native_hud;
    settings_.render_path = defaults.render_path;
    settings_.hide_cursor = defaults.hide_cursor;
    settings_.mute_background = defaults.mute_background;
    settings_.pause_background = defaults.pause_background;
    settings_.fov = defaults.fov;
    settings_.camera_shake = defaults.camera_shake;
    changed = true;
  }
  ImGui::EndChild();  // ##tab_body
  ImGui::EndTabItem();
  }

  if (tab(T("Backup"), kSettingsBackup)) {
    DrawBackup(scale);
    ImGui::EndChild();  // ##tab_body
    ImGui::EndTabItem();
  }

  if (tab(T("Advanced"), kSettingsAdvanced)) {
    changed |= DrawAdvanced(scale);
    restart_legend();
    ImGui::EndChild();  // ##tab_body
    ImGui::EndTabItem();
  }
  ImGui::EndTabBar();

  if (changed) SaveSettings();
}

// --- Game files ---------------------------------------------------------------------

void LauncherDialog::AssetJob::Start(std::filesystem::path game, uint32_t language, bool fonts,
                                     bool achievements, bool chapters) {
  Join();
  {
    std::lock_guard<std::mutex> lock(mutex);
    error.clear();
  }
  running = true;
  worker = std::thread([this, game = std::move(game), language, fonts, achievements, chapters] {
    std::string fail;
    if (fonts && !ExtractUiFonts(game, UiCacheDir(), &fail)) {
      REXLOG_WARN("launcher: game fonts: {}", fail);
    }
    if (achievements && !ExtractAchievementList(game, AchievementCacheDir(), language, &fail)) {
      REXLOG_WARN("launcher: achievement list: {}", fail);
    }
    // Optional art: a failure here doesn't stop the rest.
    std::string art_error;
    if (chapters && !ExtractChapterArt(game, DlcFolder(platform::FilesDir()), ChapterArtDir(), &art_error)) {
      REXLOG_WARN("launcher: chapter art: {}", art_error);
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      error = fail;
    }
    running = false;
    finished = true;
  });
}

void LauncherDialog::AssetJob::Join() {
  if (worker.joinable()) worker.join();
  finished = false;
}

void LauncherDialog::StartAssetJob() {
  if (!GameDataValid() || asset_job_.running) return;
  const bool fonts = !HaveGameFonts();
  const bool achievements = CachedAchievementLanguage() != settings_.language;
  // Again when the game or its add-ons change; each change tried once (a
  // copy without the art stays without it).
  static std::string chapters_tried;
  const std::string chapters_wanted = ChapterArtWanted(settings_.game_data, DlcFolder(platform::FilesDir()));
  const bool chapters = !chapters_wanted.empty() && chapters_wanted != chapters_tried;
  if (fonts || achievements || chapters) {
    if (chapters) chapters_tried = chapters_wanted;
    asset_job_.Start(settings_.game_data, settings_.language, fonts, achievements, chapters);
  }
}

// --- Saves ----------------------------------------------------------------------------

namespace {

uint64_t FolderBytes(const std::filesystem::path& dir, std::filesystem::file_time_type* newest) {
  uint64_t bytes = 0;
  std::error_code ec;
  for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
       !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    bytes += it->file_size(ec);
    if (newest) *newest = std::max(*newest, it->last_write_time(ec));
  }
  return bytes;
}

std::string FormatTime(std::filesystem::file_time_type t) {
  if (t == std::filesystem::file_time_type::min()) return "-";
#ifdef _WIN32
  // MSVC's file_clock has no to_sys (clock_cast covers it).
  const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(t);
#else
  const auto sys = std::chrono::file_clock::to_sys(t);
#endif
  const std::time_t tt = std::chrono::system_clock::to_time_t(
      std::chrono::time_point_cast<std::chrono::system_clock::duration>(sys));
  const std::tm tm = platform::LocalTime(tt);
  char text[32];
  std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &tm);
  return text;
}

// The display name in an XCONTENT_DATA header (UTF-16BE at offset 8).
std::string HeaderDisplayName(const std::filesystem::path& header) {
  std::ifstream in(header, std::ios::binary);
  char raw[8 + 256] = {};
  if (!in.read(raw, sizeof(raw))) return {};
  std::string name;
  for (int i = 0; i < 128; ++i) {
    const uint32_t c = uint8_t(raw[8 + i * 2]) << 8 | uint8_t(raw[9 + i * 2]);
    if (!c) break;
    if (c < 0x80) {
      name += char(c);
    } else if (c < 0x800) {
      name += char(0xC0 | (c >> 6));
      name += char(0x80 | (c & 0x3F));
    } else {
      name += char(0xE0 | (c >> 12));
      name += char(0x80 | ((c >> 6) & 0x3F));
      name += char(0x80 | (c & 0x3F));
    }
  }
  return name;
}

bool IsProfileFolder(const std::filesystem::directory_entry& entry) {
  const std::string name = entry.path().filename().string();
  return entry.is_directory() && name.size() == 16 &&
         std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isxdigit(c); });
}

constexpr const char* kTitleFolder = "43430817";
constexpr const char* kSaveType = "00000001";  // XContentType saved game

}  // namespace

void LauncherDialog::ScanSaves() {
  saves_scanned_ = true;
  profiles_.clear();
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(platform::FilesDir(), ec)) {
    if (!IsProfileFolder(entry)) continue;
    ProfileInfo profile;
    profile.xuid = entry.path().filename().string();
    const auto saves_dir = entry.path() / kTitleFolder / kSaveType;
    for (const auto& save : std::filesystem::directory_iterator(saves_dir, ec)) {
      if (!save.is_directory()) continue;
      SaveInfo info;
      info.name = save.path().filename().string();
      info.path = save.path();
      info.header = entry.path() / kTitleFolder / "Headers" / kSaveType / (info.name + ".header");
      info.display_name = HeaderDisplayName(info.header);
      auto newest = std::filesystem::file_time_type::min();
      info.bytes = FolderBytes(save.path(), &newest);
      info.modified = FormatTime(newest);
      for (const auto& file : std::filesystem::directory_iterator(save.path(), ec)) {
        if (file.is_regular_file(ec)) {
          info.files.emplace_back(file.path().filename().string(), file.file_size(ec));
        }
      }
      std::sort(info.files.begin(), info.files.end());
      for (const auto& [file, size] : info.files) {
        if (ReadSaveSummary(save.path() / file, &info.progress)) {
          info.has_progress = true;
          break;
        }
      }
      profile.saves.push_back(std::move(info));
    }
    ec.clear();
    if (!profile.saves.empty()) profiles_.push_back(std::move(profile));
  }
  slots_.clear();
  for (SaveSlot& slot : ListSaveSlots(platform::FilesDir())) {
    SlotView view;
    view.slot = std::move(slot);
    if (std::filesystem::is_regular_file(view.slot.save, ec)) {
      view.modified = FormatTime(std::filesystem::last_write_time(view.slot.save, ec));
      view.bytes = std::filesystem::file_size(view.slot.save, ec);
      view.has_progress = ReadSaveSummary(view.slot.save, &view.progress);
    }
    view.unlocked = CountUnlocked(ShownAchievementFile(view.slot.achievements));
    slots_.push_back(std::move(view));
  }
  // Saves elsewhere, not in the list yet: the default Files folder (after
  // picking another, or an older version's), and next to the launcher.
  other_saves_.clear();
  for (const auto& dir : {platform::DefaultFilesDir(), ScanBesideLauncher(platform::LauncherDir()).files}) {
    if (dir.empty()) continue;
    const auto file = FindSaveFile(dir);
    if (file.empty()) continue;
    const std::string bytes = [&] {
      std::ifstream in(file, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }();
    const bool listed = std::any_of(slots_.begin(), slots_.end(), [&](const SlotView& v) {
      if (std::filesystem::equivalent(v.slot.save, file, ec)) return true;
      std::ifstream in(v.slot.save, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) == bytes;
    });
    if (!listed && std::find(other_saves_.begin(), other_saves_.end(), file) == other_saves_.end()) {
      other_saves_.push_back(file);
    }
  }
}

std::pair<int, int> LauncherDialog::StoryCleared(const SaveSummary& progress) {
  if (GameDataValid() && episodes_language_ != settings_.language) {
    episodes_ = ReadEpisodes(settings_.game_data, settings_.language);
    episodes_language_ = settings_.language;
  }
  int total = 0, cleared = 0;
  for (const auto& e : episodes_) {
    const StoryRecord* r = nullptr;
    for (const auto& s : progress.stories) {
      if (s.id == e.id) r = &s;
    }
    if (e.number.ends_with("_B") && !(r && r->Reached())) continue;
    ++total;
    cleared += r && r->Cleared();
  }
  return {cleared, total};
}

bool LauncherDialog::CanImportSave() {
  if (!game_.Running() && !OverGame()) return true;
  save_message_ = T("Close the game first: it would save over the imported one.");
  return false;
}

void LauncherDialog::ImportSaveFrom(const std::filesystem::path& where) {
  page_ = Page::kSaves;
  saves_tab_request_ = kSavesInfo;
  if (!CanImportSave()) return;
  const auto file = FindSaveFile(where);
  if (file.empty()) {
    save_message_ = T("No save of this game there: ") + where.string();
    return;
  }
  std::string notice;
  // The slot's "From": what was picked or dropped (a folder reads better
  // than the save file's full path).
  std::filesystem::path source = where;
  if (source == file && file.parent_path().parent_path().filename() == "00000001") {
    // <root>/<profile>/43430817/00000001/SAVEDATA.DAT/SAVEDATA.DAT: the root.
    source = file.parent_path().parent_path().parent_path().parent_path().parent_path();
  }
  const std::string error = AddSaveSlot(file, source, platform::FilesDir(), &notice);
  if (!error.empty()) {
    save_message_ = error;
  } else {
    REXLOG_INFO("launcher: added the save {}", file.string());
    save_message_ = notice.empty() ? std::string(T("Save added: it is now the one in use.")) : notice;
  }
  saves_scanned_ = false;
  achievements_loaded_ = false;
}

// Game data > Shaders: the shader cache (build, update, where it is).
void LauncherDialog::DrawShaders(float scale) {
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };
  auto hint = [&](const char* text) {
    ColumnX(label_w);
    ImGui::PushTextWrapPos(0);
    HintText("%s", text);
    ImGui::PopTextWrapPos();
  };
  label(T("Shader cache"));
  const std::filesystem::path cache = ShaderCachePath();
  std::error_code ec;
  const bool have_cache = std::filesystem::is_regular_file(cache, ec);
  const int state = shader_build_.state;
  if (state == ShaderBuild::kRunning) {
    const int done = shader_build_.done, total = shader_build_.total;
    char text[128];
    if (total) {
      std::snprintf(text, sizeof(text), T("%d of %d shaders"), done, total);
    } else {
      std::snprintf(text, sizeof(text), "%s", T("Reading the game files..."));
    }
    // Reading the packages comes first, then translating.
    const int packages = shader_build_.packages;
    const float fraction = total ? float(done) / float(total)
                           : packages ? float(shader_build_.read) / float(packages) : 0.0f;
    ProgressBarText(fraction, ImGui::GetFrameHeight(), text);
    ColumnX(label_w);
    ImGui::BeginDisabled(shader_build_.stopping);
    if (ImGui::Button(shader_build_.stopping ? T("Stopping...") : T("Stop the build"))) {
      shader_build_.RequestStop();
    }
    ImGui::EndDisabled();
  } else if (have_cache) {
    ImGui::TextColored(kGood, T("Ready (%.0f MB)"), double(std::filesystem::file_size(cache, ec)) / 1048576.0);
    // Shaders the game patched while playing (checked once a second).
    const double now = ImGui::GetTime();
    if (now - shaders_checked_at_ > 1.0) {
      shaders_checked_at_ = now;
      shaders_not_in_cache_ = ShadersNotInCache();
      dlc_shaders_missing_ = DlcShadersMissing();
    }
    if (dlc_shaders_missing_) {
      ColumnX(label_w);
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(kRestartMark, "%s",
                         T("Downloadable content was added after the cache was built: add its "
                           "shaders, or its scenes draw black."));
      ImGui::PopTextWrapPos();
    }
    if (shaders_not_in_cache_) {
      ColumnX(label_w);
      HintText(T("%d shaders seen while playing are missing from the cache."),
                          int(shaders_not_in_cache_));
    }
  } else {
    ImGui::TextUnformatted(T("Missing: the game will stutter heavily without it"));
  }
  ColumnX(label_w);
  const std::filesystem::path tool = ShadergenPath();
  const bool have_tool = std::filesystem::is_regular_file(tool, ec);
  // Not while the game runs: it reads the cache at start and adds to it.
  ImGui::BeginDisabled(state == ShaderBuild::kRunning || !have_tool || !GameDataValid() ||
                       iso_extract_.state == IsoExtract::kRunning || game_.Running());
  // New shaders seen while playing, with a cache of the current version: only
  // those are translated (the rest is kept), so it takes seconds.
  const bool can_update = have_cache && (shaders_not_in_cache_ > 0 || dlc_shaders_missing_) &&
                          ShaderCacheVersion() == mantra::shader_cache::kVersion;
  if (can_update) {
    char text[96];
    if (shaders_not_in_cache_ > 0) {
      std::snprintf(text, sizeof(text), T("Add the %d new shaders"), int(shaders_not_in_cache_));
    } else {
      std::snprintf(text, sizeof(text), "%s", T("Add the DLC shaders"));
    }
    if (ImGui::Button(text)) {
      shader_build_.Start(tool, settings_.game_data, cache, ShaderDumpDirs(), /*update=*/true);
      message_.clear();
      play_without_shaders_ = false;
    }
    ImGui::SameLine();
  }
  // A stopped build continues where it was (mantra_shadergen takes
  // <cache>.partial); starting over drops that.
  const int stopped_at = state == ShaderBuild::kRunning ? 0 : StoppedBuildShaders();
  if (stopped_at) {
    char text[96];
    std::snprintf(text, sizeof(text), T("Continue the build (%d shaders done)"), stopped_at);
    if (ImGui::Button(text)) {
      shader_build_.Start(tool, settings_.game_data, cache, ShaderDumpDirs());
      message_.clear();
      play_without_shaders_ = false;
    }
    ImGui::SameLine();
  }
  if (ImGui::Button(stopped_at    ? T("Start over")
                    : have_cache  ? T("Rebuild all")
                                  : T("Build (about 10 minutes)"))) {
    shader_build_.Start(tool, settings_.game_data, cache, ShaderDumpDirs(), /*update=*/false,
                        /*fresh=*/true);
    message_.clear();
    play_without_shaders_ = false;
  }
  ImGui::EndDisabled();
  if (state == ShaderBuild::kStopped && stopped_at) {
    ColumnX(label_w);
    HintText("%s", T("Stopped: the next build continues from there."));
  }
  if (state == ShaderBuild::kFailed) {
    ColumnX(label_w);
    const std::string line = shader_build_.Line();
    HintText("%s%s", T("Failed: "), line.c_str());
  }
  // A cache someone shared: the same file for every player of this version.
  ColumnX(label_w);
  ImGui::BeginDisabled(state == ShaderBuild::kRunning || game_.Running() || OverGame());
  if (ImGui::Button(T("Import a cache..."))) Pick(PickFor::kShaderCache);
  ImGui::EndDisabled();
  hint(T("A shader cache (.mshc) from another player or from the repository's releases (see "
         "About) works too: import it, or drop it on this window."));
  // The releases page, where each version's mantra_shaders.mshc is.
  ColumnX(label_w);
  ImGui::PushStyleColor(ImGuiCol_TextLink, releases_link_hovered_ ? kAccent : kLink);
  if (ImGui::TextLink(T("Download the shader cache from the latest release"))) {
    OpenFolder(std::string(kRepositoryUrl) + "/releases/latest");
  }
  ImGui::PopStyleColor();
  releases_link_hovered_ = ImGui::IsItemHovered();
  if (releases_link_hovered_) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  label(T("Location"));
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(cache.parent_path().string().c_str());
  ImGui::PopTextWrapPos();
  ColumnX(label_w);
  if (ImGui::Button(T("Open the folder"))) {
    std::filesystem::create_directories(cache.parent_path(), ec);
    OpenFolder(cache.parent_path());
  }
  if (!have_tool) {
    ColumnX(label_w);
    HintText("%s", T("mantra_shadergen not found next to the game"));
  }
}

// Report an issue > Logs: this run's and earlier runs' logs.
void LauncherDialog::DrawLogs(float scale) {
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };
  auto hint = [&](const char* text) {
    ColumnX(label_w);
    ImGui::PushTextWrapPos(0);
    HintText("%s", text);
    ImGui::PopTextWrapPos();
  };
  const std::filesystem::path dir = LogDirectory();
  std::error_code ec;
  const double now = ImGui::GetTime();
  if (now - logs_checked_at_ > 2.0) {
    logs_checked_at_ = now;
    logs_.clear();
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (!entry.is_regular_file(ec) || entry.path().extension() != ".log") continue;
      logs_.push_back({entry.path(), entry.file_size(ec), entry.last_write_time(ec)});
    }
    // This launcher's own log, still in the previous Files folder.
    if (const auto& own = LogFile(); !own.empty() && own.parent_path() != dir &&
                                     std::filesystem::is_regular_file(own, ec)) {
      logs_.push_back({own, std::filesystem::file_size(own, ec), std::filesystem::last_write_time(own, ec)});
    }
    std::sort(logs_.begin(), logs_.end(),
              [](const LogEntry& a, const LogEntry& b) { return a.time > b.time; });
  }
  label(T("Location"));
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(dir.empty() ? "?" : dir.string().c_str());
  ImGui::PopTextWrapPos();
  ColumnX(label_w);
  ImGui::BeginDisabled(dir.empty());
  ImGui::PushID("logs");
  if (ImGui::Button(T("Open the folder"))) {
    std::filesystem::create_directories(dir, ec);
    OpenFolder(dir);
  }
  ImGui::PopID();
  ImGui::EndDisabled();
  hint(T("Each start writes a launcher log; the game started by Play writes the .game.log with the same number."));
  ImGui::Spacing();
  label(T("Detailed logs"));
  ImGui::BeginDisabled(SetElsewhere("log_level"));
  if (ImGui::Checkbox("##detailed_logs", &settings_.detailed_logs)) {
    ApplyDetailedLogs(settings_.detailed_logs);
    SaveSettings();
  }
  ImGui::EndDisabled();
  LockedNote("log_level");
  hint(T("For bug reports: also writes debug messages. The logs get much larger; turn it off "
         "afterwards."));
  ImGui::Spacing();
  label(T("Write log files"));
  ImGui::BeginDisabled(SetElsewhere("log_file"));
  if (ImGui::Checkbox("##log_files", &settings_.log_files)) SaveSettings();
  ImGui::EndDisabled();
  LockedNote("log_file");
  hint(T("Off: nothing is written to disk; messages only reach the in-game console and the "
         "terminal. Applies from the next start."));
  ImGui::Spacing();
  // A narrow window: the columns keep their widths and the table scrolls sideways.
  const bool narrow = ImGui::GetContentRegionAvail().x < 700 * scale;
  ImGuiTableFlags flags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
  if (narrow) flags |= ImGuiTableFlags_ScrollX;
  const float table_h = std::max(ImGui::GetContentRegionAvail().y - 8 * scale, 120 * scale);
  if (ImGui::BeginTable("##logs", 5, flags, ImVec2(0, table_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    if (narrow) {
      ImGui::TableSetupColumn(T("File"), ImGuiTableColumnFlags_WidthFixed, 260 * scale);
    } else {
      ImGui::TableSetupColumn(T("File"));
    }
    ImGui::TableSetupColumn(T("Process"), ImGuiTableColumnFlags_WidthFixed, 110 * scale);
    ImGui::TableSetupColumn(T("Size"), ImGuiTableColumnFlags_WidthFixed, 90 * scale);
    ImGui::TableSetupColumn(T("Modified"), ImGuiTableColumnFlags_WidthFixed, 170 * scale);
    ImGui::TableSetupColumn("##open", ImGuiTableColumnFlags_WidthFixed, 80 * scale);
    HeadersRow();
    const auto clock_now = std::filesystem::file_time_type::clock::now();
    const auto system_now = std::chrono::system_clock::now();
    for (size_t i = 0; i < logs_.size(); ++i) {
      const LogEntry& log = logs_[i];
      ImGui::PushID(int(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      const std::string name = log.path.filename().string();
      const bool current = !LogFile().empty() && log.path.filename() == LogFile().filename();  // moved too
      if (current) {
        ImGui::Text("%s (%s)", name.c_str(), T("this one"));
      } else {
        ImGui::TextUnformatted(name.c_str());
      }
      ImGui::TableNextColumn();
      const bool game = name.find(".game.") != std::string::npos ||
                        name.find("-game.") != std::string::npos;
      ImGui::TextUnformatted(game ? T("Game") : T("Launcher"));
      ImGui::TableNextColumn();
      if (log.size >= 1048576) {
        ImGui::Text("%.1f MB", double(log.size) / 1048576.0);
      } else {
        ImGui::Text("%.0f KB", std::ceil(double(log.size) / 1024.0));
      }
      ImGui::TableNextColumn();
      const auto system_time = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
          log.time - clock_now + system_now);
      const std::time_t t = std::chrono::system_clock::to_time_t(system_time);
      char when[32] = "";
      if (const std::tm* tm = std::localtime(&t)) std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M", tm);
      ImGui::TextUnformatted(when);
      ImGui::TableNextColumn();
      if (ImGui::SmallButton(T("Open"))) OpenFolder(log.path);
      ImGui::PopID();
    }
    if (logs_.empty()) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      HintText("%s", T("No logs yet."));
    }
    ImGui::EndTable();
  }
}

namespace {
std::filesystem::path TraceTrigger() {
  const char* trigger = std::getenv("MANTRA_TRACE_TRIGGER");
  return trigger && *trigger ? std::filesystem::path(trigger) : std::filesystem::path();
}
// This process's last request (TracePending).
std::mutex g_trace_mutex;
std::optional<std::chrono::steady_clock::time_point> g_trace_requested;
std::filesystem::file_time_type g_trace_done_before;  // <trigger>.done's time then
}  // namespace

std::filesystem::path TraceDirectory() {
  // Read once, before this process sets it for the game Play starts.
  static const std::string from_shell = [] {
    const char* dir = std::getenv("MANTRA_TRACE_DIR");
    return std::string(dir ? dir : "");
  }();
  if (!from_shell.empty()) return from_shell;
  const auto files = platform::FilesDir();
  return files.empty() ? files : files / "traces";
}

void ApplyDetailedLogs(bool on) {
  if (SetElsewhere("log_level")) return;  // --log_level etc. decide everything
  SetLive("log_level", on ? "debug" : "info");
  // After log_level, whose change callback just reset gpu to it; a level for
  // gpu from the config TOML ([log.levels]) stays.
  if (!rex::LoggingConfig().category_levels.count("gpu")) {
    rex::SetCategoryLevel(rex::log::gpu(), on ? spdlog::level::debug : spdlog::level::warn);
  }
}

std::filesystem::path TraceDoneFile() {
  const auto trigger = TraceTrigger();
  return trigger.empty() ? trigger : std::filesystem::path(trigger.string() + ".done");
}

bool RequestTrace() {
  const std::filesystem::path trigger = TraceTrigger();
  if (trigger.empty() || TracePending()) return false;
  std::error_code ec;
  std::filesystem::create_directories(trigger.parent_path(), ec);
  {
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    g_trace_requested = std::chrono::steady_clock::now();
    g_trace_done_before = std::filesystem::last_write_time(TraceDoneFile(), ec);
    if (ec) g_trace_done_before = {};
  }
  std::ofstream out(trigger);
  out.put('\n');
  REXLOG_INFO("Trace requested ({})", trigger.string());
  return bool(out);
}

bool TracePending() {
  std::error_code ec;
  const std::filesystem::path trigger = TraceTrigger();
  if (trigger.empty()) return false;
  if (std::filesystem::exists(trigger, ec)) return true;  // not picked up yet (any process's)
  std::lock_guard<std::mutex> lock(g_trace_mutex);
  if (!g_trace_requested) return false;
  // Picked up: until the traced frame ends (<trigger>.done rewritten), or
  // 10 s if it never does (the game closed meanwhile).
  const auto done = std::filesystem::last_write_time(TraceDoneFile(), ec);
  if ((!ec && done > g_trace_done_before) ||
      std::chrono::steady_clock::now() - *g_trace_requested > std::chrono::seconds(10)) {
    g_trace_requested.reset();
    return false;
  }
  return true;
}

// Report an issue > Traces: mantra writes everything it does for one frame into the
// game's log ("trace:" lines) when the trigger file appears
// (MANTRA_TRACE_TRIGGER, set at start: asura_wrath_app.h).
// Report an issue > Report: the trace button and its state.
void LauncherDialog::DrawTraceButton() {
  std::error_code ec;
  const std::filesystem::path trigger = TraceTrigger();
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("A trace records what the renderer does in one frame, for bug reports about "
                   "the picture: go to the moment that looks wrong and trace it. The newest 30 "
                   "are kept."));
  ImGui::PopTextWrapPos();
  ImGui::Spacing();
  const bool running = game_.Running() || OverGame();
  const bool picked_up = !std::filesystem::exists(trigger, ec);
  const bool waiting = TracePending();
  if (trace_was_pending_ && !waiting) traces_checked_at_ = -10.0;  // the new one is written
  trace_was_pending_ = waiting;
  ImGui::BeginDisabled(!running || waiting || trigger.empty());
  if (ImGui::Button(T("Trace the next frame"))) {
    RequestTrace();
    traces_checked_at_ = -10.0;
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (waiting) {
    HintText("%s", picked_up    ? T("Tracing...")
                              : OverGame() ? T("The game traces it once you resume.")
                                           : T("Waiting for the game..."));
  } else if (!running) {
    HintText("%s", T("Start the game first."));
  }
}

// Report an issue > Traces: the traced frames and how tracing behaves.
void LauncherDialog::DrawTraces(float scale) {
  std::error_code ec;
  // The trace files, checked every few seconds.
  const std::filesystem::path dir = TraceDirectory();
  const double now = ImGui::GetTime();
  if (now - traces_checked_at_ > 3.0) {
    traces_checked_at_ = now;
    traces_.clear();
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      const std::string name = entry.path().stem().string();
      const size_t at = name.rfind("_frame");
      if (!entry.is_regular_file(ec) || entry.path().extension() != ".log" ||
          at == std::string::npos) {
        continue;
      }
      // 2026-11-19_15-34-39_frame10306
      std::string when = name.substr(0, at);
      if (when.size() == 19) {
        when[10] = ' ';
        when[13] = when[16] = ':';
      }
      std::filesystem::path picture = entry.path();
      picture.replace_extension(".png");
      if (!std::filesystem::is_regular_file(picture, ec)) picture.clear();
      traces_.push_back({entry.path(), when, std::strtoull(name.c_str() + at + 6, nullptr, 10),
                         entry.file_size(ec), picture});
    }
    std::sort(traces_.begin(), traces_.end(),
              [](const TraceEntry& a, const TraceEntry& b) { return a.when > b.when; });
  }
  ImGui::Spacing();
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Location"));
  LabelGap(label_w);
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(dir.empty() ? "?" : dir.string().c_str());
  ImGui::PopTextWrapPos();
  ColumnX(label_w);
  ImGui::BeginDisabled(dir.empty());
  if (ImGui::Button(T("Open the folder"))) {
    std::filesystem::create_directories(dir, ec);
    OpenFolder(dir);
  }
  ImGui::EndDisabled();
  // How tracing behaves (were Settings > System > Frame traces).
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };
  bool changed = false;
  label(T("Save the picture"));
  changed |= ImGui::Checkbox("##trace_picture", &settings_.trace_picture);
  ImGui::SameLine();
  HintText("%s", T("The traced frame as a .png next to its trace."));
  label(T("Show a notice"));
  changed |= ImGui::Checkbox("##trace_notice", &settings_.trace_notice);
  ImGui::SameLine();
  ImGui::BeginDisabled(!settings_.trace_notice);
  {
    const char* positions[] = {T("Top left"),    T("Top"),    T("Top right"),
                               T("Bottom left"), T("Bottom"), T("Bottom right")};
    ImGui::SetNextItemWidth(FieldWidth(label_w, 220 * scale));
    changed |= ImGui::Combo("##trace_position", &settings_.trace_notice_position, positions, 6);
  }
  ImGui::EndDisabled();
  if (changed) {
    SetTraceOptions(
        {settings_.trace_notice, settings_.trace_notice_position, settings_.trace_picture});
    SaveSettings();
  }
  ImGui::Spacing();
  if (traces_.empty()) {
    HintText("%s", T("No traces yet."));
    return;
  }
  // A narrow window: the columns keep their widths and the table scrolls sideways.
  const bool narrow = ImGui::GetContentRegionAvail().x < 820 * scale;
  ImGuiTableFlags flags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
  if (narrow) flags |= ImGuiTableFlags_ScrollX;
  const float table_h = std::max(ImGui::GetContentRegionAvail().y - 8 * scale, 160 * scale);
  if (ImGui::BeginTable("##traces", 5, flags, ImVec2(0, table_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    if (narrow) {
      ImGui::TableSetupColumn(T("File"), ImGuiTableColumnFlags_WidthFixed, 260 * scale);
    } else {
      ImGui::TableSetupColumn(T("File"));
    }
    ImGui::TableSetupColumn(T("Frame"), ImGuiTableColumnFlags_WidthFixed, 100 * scale);
    ImGui::TableSetupColumn(T("Size"), ImGuiTableColumnFlags_WidthFixed, 90 * scale);
    ImGui::TableSetupColumn(T("When"), ImGuiTableColumnFlags_WidthFixed, 190 * scale);
    ImGui::TableSetupColumn("##open", ImGuiTableColumnFlags_WidthFixed, 170 * scale);
    HeadersRow();
    for (size_t i = 0; i < traces_.size(); ++i) {
      const TraceEntry& trace = traces_[i];
      ImGui::PushID(int(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(trace.file.filename().string().c_str());
      ImGui::TableNextColumn();
      ImGui::Text("%llu", static_cast<unsigned long long>(trace.swap));
      ImGui::TableNextColumn();
      if (trace.size >= 1048576) {
        ImGui::Text("%.1f MB", double(trace.size) / 1048576.0);
      } else {
        ImGui::Text("%.0f KB", std::ceil(double(trace.size) / 1024.0));
      }
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(trace.when.c_str());
      ImGui::TableNextColumn();
      if (ImGui::SmallButton(T("Open"))) OpenFolder(trace.file);
      if (!trace.picture.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton(T("Picture"))) OpenFolder(trace.picture);
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
}

void LauncherDialog::ReportJob::Join() {
  if (worker.joinable()) worker.join();
}

void LauncherDialog::DlcJob::Join() {
  if (worker.joinable()) worker.join();
}

bool LauncherDialog::StartDlcShaderUpdate() {
  std::error_code ec;
  const auto tool = ShadergenPath();
  if (shader_build_.state == ShaderBuild::kRunning || game_.Running() || OverGame() ||
      !std::filesystem::is_regular_file(tool, ec) || !GameDataValid() ||
      ShaderCacheVersion() != mantra::shader_cache::kVersion || !DlcShadersMissing()) {
    return false;
  }
  shader_build_.Start(tool, settings_.game_data, ShaderCachePath(), ShaderDumpDirs(),
                      /*update=*/true);
  return true;
}

bool LauncherDialog::InstallDlc(const std::filesystem::path& path, bool again) {
  std::vector<std::filesystem::path> packages, folders, zips;
  FindDlcPackages(path, &packages, &folders, &zips);
  if (packages.empty() && folders.empty() && zips.empty()) return false;
  page_ = Page::kSaves;
  saves_tab_request_ = kSavesDlc;
  // The game reads them while it runs.
  if (game_.Running() || OverGame()) {
    dlc_message_ = T("Close the game before adding downloadable content.");
    return true;
  }
  if (dlc_job_.state == DlcJob::kRunning) {
    dlc_message_ = T("Wait for the current task to finish");
    return true;
  }
  dlc_pending_.clear();
  dlc_pending_names_.clear();
  // Already added: say so first (adding again replaces it).
  if (!again) {
    std::vector<std::string> names = AlreadyAddedDlcs(platform::FilesDir(), packages, folders, zips);
    if (!names.empty()) {
      dlc_pending_ = path;
      dlc_pending_names_ = std::move(names);
      dlc_message_.clear();
      return true;
    }
  }
  StartDlcInstall(std::move(packages), std::move(folders), std::move(zips));
  return true;
}

void LauncherDialog::StartDlcInstall(std::vector<std::filesystem::path> packages,
                                     std::vector<std::filesystem::path> folders,
                                     std::vector<std::filesystem::path> zips) {
  dlc_job_.Join();
  dlc_job_.progress.done = 0;
  dlc_job_.progress.total = 0;
  dlc_job_.progress.cancel = false;
  dlc_job_.state = DlcJob::kRunning;
  dlc_message_.clear();
  const std::filesystem::path files = platform::FilesDir();
  dlc_job_.worker = std::thread([this, files, packages, folders, zips] {
    int installed = 0;
    std::string errors;
    auto one = [&](const std::filesystem::path& p, bool folder) {
      if (dlc_job_.progress.cancel) return;
      {
        std::lock_guard<std::mutex> lock(dlc_job_.mutex);
        dlc_job_.current = p.filename().string();
      }
      dlc_job_.progress.done = 0;
      dlc_job_.progress.total = 0;
      std::string error;
      const bool ok = folder ? InstallDlcFolder(files, p, &dlc_job_.progress, &error)
                             : InstallDlcPackage(files, p, &dlc_job_.progress, &error);
      if (ok) {
        ++installed;
      } else {
        if (!errors.empty()) errors += "\n";
        errors += p.filename().string() + ": " + error;
      }
    };
    for (const auto& p : packages) one(p, false);
    for (const auto& p : folders) one(p, true);
    // Zips: the packages anywhere in them, unpacked one at a time.
    for (const auto& zip : zips) {
      if (dlc_job_.progress.cancel) break;
      std::string error;
      const auto step = [this](const std::string& name) {
        std::lock_guard<std::mutex> lock(dlc_job_.mutex);
        dlc_job_.current = name;
      };
      if (!InstallDlcZip(files, zip, &dlc_job_.progress, step, &installed, &error)) {
        if (!errors.empty()) errors += "\n";
        errors += zip.filename().string() + ": " + error;
      }
    }
    std::lock_guard<std::mutex> lock(dlc_job_.mutex);
    dlc_job_.current.clear();
    char text[128];
    std::snprintf(text, sizeof(text), T("Added %d."), installed);
    dlc_job_.message = errors.empty() ? std::string(text) : std::string(text) + "\n" + errors;
    dlc_job_.state = errors.empty() ? DlcJob::kDone : DlcJob::kFailed;
  });
}

void LauncherDialog::AddDlcBesideLauncher() {
  if (game_.Running() || OverGame() || dlc_job_.state == DlcJob::kRunning) return;
  namespace fs = std::filesystem;
  const fs::path files = platform::FilesDir();
  std::error_code ec;
  const fs::path installed = fs::weakly_canonical(DlcFolder(files), ec);
  std::vector<fs::path> packages, folders, zips;
  FindDlcPackages(platform::LauncherDir(), &packages, &folders, &zips, 3);
  // Not the installed ones themselves (a Files folder kept there), nor
  // what is added already.
  auto keep_new = [&](std::vector<fs::path>& list, int kind) {
    std::vector<fs::path> kept;
    for (const fs::path& p : list) {
      std::error_code pec;
      const fs::path rel = fs::weakly_canonical(p, pec).lexically_relative(installed);
      if (!installed.empty() && !rel.empty() && *rel.begin() != "..") continue;
      const std::vector<fs::path> one{p}, none;
      if (!AlreadyAddedDlcs(files, kind == 0 ? one : none, kind == 1 ? one : none,
                            kind == 2 ? one : none).empty()) {
        continue;
      }
      kept.push_back(p);
    }
    list = std::move(kept);
  };
  keep_new(packages, 0);
  keep_new(folders, 1);
  keep_new(zips, 2);
  if (packages.empty() && folders.empty() && zips.empty()) return;
  page_ = Page::kSaves;
  saves_tab_request_ = kSavesDlc;
  StartDlcInstall(std::move(packages), std::move(folders), std::move(zips));
}

// Game data > DLC: the add-ons, whether each is there, and adding them.
void LauncherDialog::DrawDlc(float scale) {
  const int state = dlc_job_.state;
  const double now = ImGui::GetTime();
  if (state != DlcJob::kRunning && now - dlcs_checked_at_ > 2.0) {
    dlcs_ = ScanDlcs(platform::FilesDir());
    dlcs_checked_at_ = now;
  }
  // Where they go, first; the long explanation is at the bottom.
  ImGui::TextUnformatted(T("Folder"));
  ImGui::PushTextWrapPos(0);
  HintText("%s", DlcFolder(platform::FilesDir()).string().c_str());
  ImGui::PopTextWrapPos();

  int installed = 0;
  for (const auto& d : dlcs_) installed += d.state == DlcState::kInstalled;
  SubHeading(HeadingFont(), T("Downloadable content"), scale);
  HintText(T("%d of %d added"), installed, int(dlcs_.size()));
  ImGui::Spacing();
  // Two columns: what it is and whether it's there (taking the width), then
  // its size and buttons.
  const float pad = 2 * ImGui::GetStyle().FramePadding.x;
  const float side_w = std::max({ImGui::CalcTextSize(T("Remove")).x + pad,
                                 ImGui::CalcTextSize(T("Extract")).x + pad,
                                 ImGui::CalcTextSize("999.9 GB").x});
  const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH;
  if (ImGui::BeginTable("##dlcs", 2, flags)) {
    ImGui::TableSetupColumn("about", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("actions", ImGuiTableColumnFlags_WidthFixed, side_w);
    // Right-aligned in the second column.
    auto right = [&](float w) {
      const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - w;
      if (x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(x);
    };
    for (const auto& d : dlcs_) {
      ImGui::PushID(d.package.c_str());
      const std::string key = "dlc:" + d.package;
      const bool armed = confirm_ == key;
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(d.name.c_str());
      if (!d.about.empty()) HintText("%s", T(d.about.c_str()));
      switch (d.state) {
        case DlcState::kMissing: HintText("%s", T("Not added")); break;
        case DlcState::kPackage:
          ImGui::TextColored(kRestartMark, "%s", T("Not extracted yet"));
          break;
        case DlcState::kEmpty: ImGui::TextColored(kRestartMark, "%s", T("Empty folder")); break;
        case DlcState::kInstalled:
          ImGui::TextColored(kGood, "%s", T("Added: loads with the game"));
          break;
      }
      if (armed) ImGui::TextColored(kAccent, "%s", T("Click again to remove it"));
      ImGui::PopTextWrapPos();
      ImGui::TableNextColumn();
      if (d.state == DlcState::kInstalled) {
        const std::string size = FormatBytes(d.bytes);
        right(ImGui::CalcTextSize(size.c_str()).x);
        HintText("%s", size.c_str());
      }
      ImGui::BeginDisabled(state == DlcJob::kRunning || game_.Running() || OverGame());
      if (d.state == DlcState::kPackage) {
        right(ImGui::CalcTextSize(T("Extract")).x + pad);
        if (ImGui::SmallButton(T("Extract"))) InstallDlc(d.path);
      }
      if (d.state != DlcState::kMissing) {
        right(ImGui::CalcTextSize(T("Remove")).x + pad);
        if (armed) ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
        const bool clicked = ImGui::SmallButton((std::string(T("Remove")) + "##remove").c_str());
        if (armed) ImGui::PopStyleColor();
        if (clicked && !armed) {
          confirm_ = key;
        } else if (clicked) {
          confirm_.clear();
          std::string error;
          dlc_message_ = RemoveDlc(platform::FilesDir(), d.package, &error)
                             ? std::string(T("Removed.")) : T("Could not remove it: ") + error;
          dlcs_checked_at_ = -10.0;
        }
      }
      ImGui::EndDisabled();
      ImGui::PopID();
    }
    ImGui::EndTable();
  }

  ImGui::Spacing();
  if (state == DlcJob::kRunning) {
    std::string current;
    {
      std::lock_guard<std::mutex> lock(dlc_job_.mutex);
      current = dlc_job_.current;
    }
    const uint64_t total = dlc_job_.progress.total, done = dlc_job_.progress.done;
    const std::string overlay = FormatBytes(done) + " / " + FormatBytes(total);
    ImGui::TextUnformatted((std::string(T("Extracting")) + " " + current).c_str());
    ImGui::ProgressBar(total ? float(double(done) / double(total)) : 0.0f, ImVec2(-90 * scale, 0),
                       overlay.c_str());
    ImGui::SameLine();
    if (ImGui::Button(T("Cancel"), ImVec2(-1, 0))) dlc_job_.progress.cancel = true;
  } else {
    if (state == DlcJob::kDone || state == DlcJob::kFailed) {
      std::lock_guard<std::mutex> lock(dlc_job_.mutex);
      dlc_message_ = dlc_job_.message;
      const bool added = state == DlcJob::kDone;
      dlc_job_.state = DlcJob::kIdle;
      dlcs_checked_at_ = -10.0;
      if (added) StartAssetJob();  // the add-on's chapter picture (Progress)
      // The add-ons bring shaders of their own: add them to the cache now
      // (only the new ones are translated).
      if (added && settings_.dlc_shaders && StartDlcShaderUpdate()) {
        dlc_message_ += std::string("\n") + T("Adding its shaders to the shader cache (Game data > Shaders).");
      }
    }
    if (!dlc_pending_.empty()) {
      std::string names;
      for (const std::string& n : dlc_pending_names_) names += (names.empty() ? "" : ", ") + n;
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(kRestartMark, "%s%s", T("Already added: "), names.c_str());
      HintText("%s", T("Extracting it again replaces what is there."));
      ImGui::PopTextWrapPos();
      ImGui::BeginDisabled(game_.Running() || OverGame());
      if (ImGui::Button(T("Extract again"))) {
        const std::filesystem::path pending = dlc_pending_;
        InstallDlc(pending, true);
      }
      ImGui::EndDisabled();
      ImGui::SameLine();
      if (ImGui::Button(T("Cancel"))) {
        dlc_pending_.clear();
        dlc_pending_names_.clear();
      }
      ImGui::Spacing();
    }
    if (ImGui::Checkbox(T("Rebuild the shader cache after adding DLC"), &settings_.dlc_shaders)) {
      SaveSettings();
    }
    ImGui::PushTextWrapPos(0);
    HintText("%s", T("Adds a new DLC's shaders to the cache after extracting it. Off: add them "
                     "in Game data > Shaders, or its scenes can draw black."));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    // One above the other, as wide as the widest (the whole line at most).
    const float buttons_w =
        std::min(ImGui::GetContentRegionAvail().x,
                 std::max({ButtonWidth(T("Add a package...")), ButtonWidth(T("Add a folder...")),
                           ButtonWidth(T("Open the folder"))}));
    ImGui::BeginDisabled(game_.Running() || OverGame());
    if (ImGui::Button(T("Add a package..."), ImVec2(buttons_w, 0))) Pick(PickFor::kDlcPackage);
    if (ImGui::Button(T("Add a folder..."), ImVec2(buttons_w, 0))) Pick(PickFor::kDlcFolder);
    ImGui::EndDisabled();
    if (ImGui::Button(T("Open the folder"), ImVec2(buttons_w, 0))) {
      std::error_code ec;
      std::filesystem::create_directories(DlcFolder(platform::FilesDir()), ec);
      if (!OpenFolder(DlcFolder(platform::FilesDir()))) dlc_message_ = T("Could not run xdg-open.");
    }
  }
  if (!dlc_message_.empty()) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(dlc_message_.c_str());
    ImGui::PopTextWrapPos();
  }
  ImGui::Spacing();
  ImGui::Spacing();
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("The Xbox 360 add-on episodes. Add their .zip files, the package files "
                   "(42-character names) or a folder holding them: drop them here or use the "
                   "buttons. Each is extracted once."));
  ImGui::PopTextWrapPos();
}


namespace {
// Regular files in dir with this extension, newest first.
std::vector<std::filesystem::path> NewestFirst(const std::filesystem::path& dir,
                                               const char* extension) {
  std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (entry.is_regular_file(ec) && entry.path().extension() == extension) {
      found.emplace_back(entry.last_write_time(ec), entry.path());
    }
  }
  std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::filesystem::path> paths;
  for (auto& [time, path] : found) paths.push_back(std::move(path));
  return paths;
}

bool IsGameLog(const std::filesystem::path& path) {
  const std::string name = path.filename().string();
  return name.find(".game.") != std::string::npos || name.find("-game.") != std::string::npos;
}
}  // namespace


// The zip of a report, in the background (report_job_).
void LauncherDialog::StartReportZip(std::vector<ZipEntry> entries) {
  char stamp[32] = "report";
  const std::time_t t = std::time(nullptr);
  if (const std::tm* tm = std::localtime(&t)) {
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", tm);
  }
  const std::filesystem::path zip =
      platform::FilesDir() / "reports" / ("asura_wrath_report_" + std::string(stamp) + ".zip");
  report_job_.Join();
  rex::FlushLogging();
  report_job_.state = ReportJob::kRunning;
  report_job_.worker = std::thread([this, zip, entries = std::move(entries)] {
    std::string error;
    std::vector<std::string> skipped;
    const bool ok = WriteZip(zip, entries, &error, &skipped);
    std::lock_guard<std::mutex> lock(report_job_.mutex);
    report_job_.zip = ok ? zip : std::filesystem::path();
    if (ok) {
      std::error_code ec;
      report_job_.message = FormatBytes(std::filesystem::file_size(zip, ec));
      if (!skipped.empty()) {
        report_job_.message += std::string(", ") + T("could not read:");
        for (const auto& name : skipped) report_job_.message += " " + name;
      }
    } else {
      report_job_.message = error;
    }
    REXLOG_INFO("Report {}: {}", ok ? zip.string() : "failed", report_job_.message);
    report_job_.state = ok ? ReportJob::kDone : ReportJob::kFailed;
  });
}

// The last game file check (game/game_check.h), with the system's details.
static void AddGameCheck(std::vector<ZipEntry>& entries) {
  std::error_code ec;
  const std::filesystem::path check = platform::CacheDir() / "game_check.txt";
  if (std::filesystem::is_regular_file(check, ec)) entries.push_back({"game_check.txt", check, {}});
}

// --- Debug run ---------------------------------------------------------------

// Play with Debug run on: Detailed logs for this game (put back when it ends),
// and what is there now, to tell what the run added.
void LauncherDialog::StartDebugRun() {
  DebugRun& r = debug_run_state_;
  r = {};
  r.active = true;
  r.detailed_before = settings_.detailed_logs;
  r.started = std::chrono::steady_clock::now();
  for (const auto& trace : NewestFirst(TraceDirectory(), ".log")) {
    r.traces_before.insert(trace.filename().string());
  }
  if (!settings_.detailed_logs && !SetElsewhere("log_level")) {
    settings_.detailed_logs = true;  // the game reads it from launcher.cfg
    ApplyDetailedLogs(true);
    SaveSettings();
  }
  REXLOG_INFO("launcher: debug run (detailed logs {})",
              settings_.detailed_logs ? "on" : "set elsewhere");
}

void LauncherDialog::EndDebugRun(bool failed) {
  DebugRun& r = debug_run_state_;
  r.active = false;
  r.summary = true;
  r.failed = failed;
  r.exit_text = game_.exit_text;
  r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - r.started).count();
  r.game_log = game_.log_file;
  r.launcher_log = LogFile();
  r.traces.clear();
  for (const auto& trace : NewestFirst(TraceDirectory(), ".log")) {
    if (!r.traces_before.count(trace.filename().string())) r.traces.push_back(trace);
  }
  std::reverse(r.traces.begin(), r.traces.end());  // in the order taken
  r.include.assign(r.traces.size(), 1);
  r.thumbs.clear();
  r.thumbs_loaded = false;
  if (settings_.detailed_logs != r.detailed_before) {
    settings_.detailed_logs = r.detailed_before;
    ApplyDetailedLogs(r.detailed_before);
    SaveSettings();
  }
  if (report_job_.state != ReportJob::kRunning) report_job_.state = ReportJob::kIdle;
  REXLOG_INFO("launcher: debug run ended after {:.0f} s ({}), {} traces", r.seconds,
              r.exit_text, r.traces.size());
}

// The debug run's end: how long, how it ended, its log and traces, and a
// report .zip of them.
void LauncherDialog::DrawDebugRunSummary(float scale) {
  DebugRun& r = debug_run_state_;
  constexpr const char* kId = "##debug_run_summary";
  if (r.summary && !ImGui::IsPopupOpen(kId)) ImGui::OpenPopup(kId);
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  // Most of the window (the trace pictures want room); all of a small one.
  {
    const ImVec2 v = viewport->Size;
    const bool small_screen = v.x < 800 || v.y < 600;
    ImGui::SetNextWindowSize(small_screen ? v : ImVec2(std::floor(v.x * 0.72f), std::floor(v.y * 0.75f)));
  }
  ImGui::PushFont(font_, 20.0f * scale);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * scale, 22 * scale));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.11f, 0.10f, 0.10f, 0.98f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.55f));
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.93f, 0.88f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.72f, 0.69f, 0.64f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.30f, 0.27f, 0.25f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.42f, 0.37f, 0.33f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.80f, 0.33f, 0.18f, 0.9f));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2.0f * scale);
  ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0.22f, 0.20f, 0.19f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0.42f, 0.37f, 0.33f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(0.40f, 0.36f, 0.33f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.15f, 0.14f, 0.13f, 1.0f));
  if (ImGui::BeginPopupModal(kId, nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar)) {
    std::error_code ec;
    ImGui::PushTextWrapPos(0);
    ImGui::PushFont(font_, 26.0f * scale);
    ImGui::TextUnformatted(T("Debug run finished"));
    ImGui::PopFont();
    const int total = int(r.seconds + 0.5);
    char played[64];
    std::snprintf(played, sizeof(played), T("%d min %02d s"), total / 60, total % 60);
    auto size_of = [&](const std::filesystem::path& file) -> uint64_t {
      return !file.empty() && std::filesystem::is_regular_file(file, ec)
                 ? std::filesystem::file_size(file, ec) : 0;
    };
    uint64_t trace_bytes = 0;
    for (const auto& trace : r.traces) {
      std::filesystem::path picture = trace;
      picture.replace_extension(".png");
      trace_bytes += size_of(trace) + size_of(picture);
    }
    const ImVec4 bad(1.0f, 0.55f, 0.40f, 1.0f), good(0.55f, 0.88f, 0.55f, 1.0f);
    // A file's line: its name and size (the folder is a button away).
    auto file_row = [&](const char* what, const std::filesystem::path& file) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(what);
      if (file.empty() || !std::filesystem::is_regular_file(file, ec)) {
        ImGui::TextDisabled("%s", T("None"));
        return;
      }
      ImGui::Text("%s  (%s)", file.filename().string().c_str(), FormatBytes(size_of(file)).c_str());
    };
    ImGui::Spacing();
    // The report status and the buttons, kept at the bottom.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float footer_h = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeight() +
                           5 * style.ItemSpacing.y;
    if (ImGui::BeginTabBar("##debug_run_tabs")) {
      if (ImGui::BeginTabItem(T("Summary"))) {
        ImGui::Spacing();
        if (r.failed) {
          ImGui::TextColored(bad, T("The game closed with an error (%s) after %s."),
                             r.exit_text.c_str(), played);
        } else {
          ImGui::TextColored(good, T("The game ran for %s and closed normally."), played);
        }
        ImGui::Spacing();
        ImGui::Text("%s: %s", T("Game log"), FormatBytes(size_of(r.game_log)).c_str());
        ImGui::Text("%s: %s", T("Launcher log"), FormatBytes(size_of(r.launcher_log)).c_str());
        ImGui::Text("%s: %d (%s)", T("Frame traces taken"), int(r.traces.size()),
                    FormatBytes(trace_bytes).c_str());
        if (!r.traces.empty()) {
          const int picked = int(std::count(r.include.begin(), r.include.end(), 1));
          ImGui::TextDisabled(T("%d of %d go in the report (Traces tab)"), picked,
                              int(r.traces.size()));
        }
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(T("Logs"))) {
        ImGui::Spacing();
        file_row(T("Game log"), r.game_log);
        ImGui::Spacing();
        file_row(T("Launcher log"), r.launcher_log);
        ImGui::Spacing();
        if (ImGui::Button(T("Open the logs folder"))) OpenFolder(LogDirectory());
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(T("Traces"))) {
        ImGui::Spacing();
        if (r.traces.empty()) {
          ImGui::TextDisabled("%s", T("None"));
        } else {
          if (!r.thumbs_loaded) {
            r.thumbs_loaded = true;
            r.thumbs.clear();
            for (const auto& trace : r.traces) {
              std::filesystem::path picture = trace;
              picture.replace_extension(".png");
              r.thumbs.push_back(LoadImage(picture, false));
            }
          }
          ImGui::TextDisabled("%s", T("Click a picture to leave it out of the report, or put it back."));
          // A grid of the pictures, three across; the picked ones framed.
          const float avail = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
          const float gap = 10 * scale;
          const int columns = std::clamp(int(avail / (240 * scale)), 2, 5);
          const float cell_w = std::floor((avail - gap * (columns - 1)) / columns);
          const float cell_h = std::floor(cell_w * 9.0f / 16.0f);
          const int rows = int((r.traces.size() + columns - 1) / columns);
          (void)rows;
          const float grid_h = std::max(cell_h + gap, ImGui::GetContentRegionAvail().y - footer_h -
                                                          ImGui::GetFrameHeightWithSpacing());
          if (ImGui::BeginChild("##debug_traces", ImVec2(0, grid_h))) {
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const ImU32 accent = IM_COL32(204, 84, 46, 255);
            for (size_t t = 0; t < r.traces.size(); ++t) {
              if (t % columns) ImGui::SameLine(0, gap);
              ImGui::PushID(int(t));
              ImGui::BeginGroup();
              const ImVec2 p0 = ImGui::GetCursorScreenPos();
              const ImVec2 p1(p0.x + cell_w, p0.y + cell_h);
              if (ImGui::InvisibleButton("##pick", ImVec2(cell_w, cell_h))) {
                r.include[t] = !r.include[t];
              }
              const bool hovered = ImGui::IsItemHovered();
              const bool on = r.include[t];
              const Image& thumb = r.thumbs[t];
              if (thumb.texture) {
                draw->AddImage(reinterpret_cast<ImTextureID>(thumb.texture.get()), p0, p1,
                               ImVec2(0, 0), ImVec2(1, 1),
                               on ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 70));
              } else {
                draw->AddRectFilled(p0, p1, IM_COL32(40, 37, 35, 255));
                draw->AddText(ImVec2(p0.x + 8 * scale, p0.y + 8 * scale), IM_COL32(180, 172, 160, 255),
                              T("No picture"));
              }
              if (on) draw->AddRect(p0, p1, accent, 0, 0, 3 * scale);
              else if (hovered) draw->AddRect(p0, p1, IM_COL32(180, 172, 160, 255), 0, 0, 1.5f * scale);
              // A check mark in the corner.
              const float box = 22 * scale;
              const ImVec2 b0(p0.x + 6 * scale, p0.y + 6 * scale), b1(b0.x + box, b0.y + box);
              draw->AddRectFilled(b0, b1, on ? accent : IM_COL32(20, 18, 17, 200), 3 * scale);
              draw->AddRect(b0, b1, IM_COL32(240, 235, 225, 255), 3 * scale, 0, 1.5f * scale);
              if (on) {
                draw->AddLine(ImVec2(b0.x + box * 0.22f, b0.y + box * 0.52f),
                              ImVec2(b0.x + box * 0.42f, b0.y + box * 0.72f), IM_COL32_WHITE, 2.5f * scale);
                draw->AddLine(ImVec2(b0.x + box * 0.42f, b0.y + box * 0.72f),
                              ImVec2(b0.x + box * 0.80f, b0.y + box * 0.28f), IM_COL32_WHITE, 2.5f * scale);
              }
              ImGui::EndGroup();
              ImGui::PopID();
            }
          }
          ImGui::EndChild();
          if (ImGui::Button(T("Open the folder"))) OpenFolder(TraceDirectory());
        }
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
    if (const float y = ImGui::GetWindowHeight() - style.WindowPadding.y - footer_h;
        ImGui::GetCursorPosY() < y) {
      ImGui::SetCursorPosY(y);
    }
    ImGui::Separator();
    ImGui::Spacing();
    const int state = report_job_.state;
    if (state == ReportJob::kRunning) {
      ImGui::TextDisabled("%s", T("Writing the report..."));
    } else if (state == ReportJob::kDone || state == ReportJob::kFailed) {
      std::filesystem::path zip;
      std::string message;
      {
        std::lock_guard<std::mutex> lock(report_job_.mutex);
        zip = report_job_.zip;
        message = report_job_.message;
      }
      if (zip.empty()) {
        ImGui::TextColored(bad, "%s %s", T("Could not write the report:"), message.c_str());
      } else {
        ImGui::TextColored(good, "%s %s (%s)", T("Report written:"),
                           zip.filename().string().c_str(), message.c_str());
      }
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::Spacing();
    const bool written = state == ReportJob::kDone;
    const float w = 190 * scale;
    // Bottom right, as dialogs have them.
    {
      const float row = w * 1.3f + ImGui::GetStyle().ItemSpacing.x + w * 0.7f;
      const float avail = ImGui::GetContentRegionAvail().x;
      if (avail > row) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - row);
    }
    ImGui::BeginDisabled(state == ReportJob::kRunning);
    if (!written) {
      if (ImGui::Button(T("Create report"), ImVec2(w * 1.3f, 0))) {
        std::vector<ZipEntry> entries;
        entries.push_back({"system.txt", {}, SystemReportText()});
        AddGameCheck(entries);
        if (std::filesystem::is_regular_file(settings_path_, ec)) {
          entries.push_back({"launcher.cfg", settings_path_, {}});
        }
        entries.push_back({"debug_run.txt", {},
                           fmt::format("Debug run: {} s, {} ({}), {} traces\n", total,
                                       r.failed ? "closed with an error" : "closed normally",
                                       r.exit_text, r.traces.size())});
        for (const auto& log : {r.game_log, r.launcher_log}) {
          if (!log.empty() && std::filesystem::is_regular_file(log, ec)) {
            entries.push_back({"logs/" + log.filename().string(), log, {}});
          }
        }
        for (size_t t = 0; t < r.traces.size(); ++t) {
          if (!r.include[t]) continue;
          const auto& trace = r.traces[t];
          entries.push_back({"traces/" + trace.filename().string(), trace, {}});
          std::filesystem::path picture = trace;
          picture.replace_extension(".png");
          if (std::filesystem::is_regular_file(picture, ec)) {
            entries.push_back({"traces/" + picture.filename().string(), picture, {}});
          }
        }
        StartReportZip(std::move(entries));
      }
    } else if (ImGui::Button(T("Open the report's folder"), ImVec2(w * 1.3f, 0))) {
      std::lock_guard<std::mutex> lock(report_job_.mutex);
      OpenFolder(report_job_.zip.parent_path());
    }
    ImGui::SameLine();
    const bool back = ImGui::IsKeyPressed(ImGuiKey_Escape) ||
                      ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight);
    if (ImGui::Button((std::string(T("Close")) + "##debug_close").c_str(), ImVec2(w * 0.7f, 0)) ||
        back) {
      r.summary = false;
      r.thumbs.clear();  // the pictures' textures
      r.thumbs_loaded = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
  }
  ImGui::PopStyleColor(14);
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
}

// Report an issue: everything a bug report needs, in one .zip, plus the
// frame trace (was Report an issue > Traces).
void LauncherDialog::DrawReport(float scale) {
  if (!ImGui::BeginTabBar("##report_tabs")) return;
  // Its tabs, for LB / RB as on the other pages.
  auto tab = [&](const char* name, int index, void (LauncherDialog::*body)(float)) {
    const ImGuiTabItemFlags flags =
        report_tab_request_ == index ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    page_tabs_.push_back(index);
    if (!ImGui::BeginTabItem(name, nullptr, flags)) return;
    page_tab_shown_ = index;
    if (report_tab_request_ < 0 || report_tab_request_ == index) FocusPanelHere();
    if (report_tab_request_ == index) report_tab_request_ = -1;
    ImGui::Spacing();
    if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) (this->*body)(scale);
    ImGui::EndChild();
    ImGui::EndTabItem();
  };
  tab(T("Report"), 0, &LauncherDialog::DrawReportBundle);
  tab(T("Logs"), 1, &LauncherDialog::DrawLogs);
  tab(T("Traces"), 2, &LauncherDialog::DrawTraces);
  ImGui::EndTabBar();
}

void LauncherDialog::DrawReportBundle(float scale) {
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  ImGui::PushTextWrapPos(0);
  HintText("%s", T("One .zip with what a bug report needs: attach it to your report with what "
                   "you did and what went wrong."));
  ImGui::PopTextWrapPos();

  // First, since a trace has to be taken before the report that includes it.
  SubHeading(HeadingFont(), T("Frame trace"), scale);
  DrawTraceButton();

  SubHeading(HeadingFont(), T("What goes in"), scale);
  ReportParts& parts = report_parts_;
  auto part = [&](const char* id, const char* text, bool* on, const char* hint) {
    ImGui::Checkbox(id, on);
    ImGui::SameLine();
    ImGui::TextUnformatted(text);
    if (hint) HintBeside(hint, ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x, 200 * scale);
  };
  part("##r_system", T("This computer"), &parts.system, T("Version, system, graphics card"));
  part("##r_settings", T("Settings"), &parts.settings, nullptr);
  // Logs and traces: the last, all, none, or the ones picked from the list.
  const std::vector<std::filesystem::path> logs = NewestFirst(LogDirectory(), ".log");
  const std::vector<std::filesystem::path> traces = NewestFirst(TraceDirectory(), ".log");
  auto choice = [&](const char* id, const char* text, int* mode, std::set<std::string>* picked,
                    const std::vector<std::filesystem::path>& files, const char* last_hint,
                    const char* hint) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
    const char* modes[] = {T("Last"), T("All"), T("None"), T("Custom")};
    ImGui::SetNextItemWidth(160 * scale);
    ImGui::Combo(id, mode, modes, 4);
    const char* shown = *mode == ReportParts::kLast ? last_hint : hint ? hint : "";
    if (*shown) HintBeside(shown, label_w, 200 * scale);
    if (*mode != ReportParts::kCustom) return;
    ImGui::PushID(id);
    if (files.empty()) {
      ColumnX(label_w);
      HintText("%s", T("None yet."));
    }
    std::error_code ec;
    for (const auto& file : files) {
      const std::string name = file.filename().string();
      bool on = picked->count(name) != 0;
      ColumnX(label_w);
      if (ImGui::Checkbox(name.c_str(), &on)) {
        if (on) picked->insert(name); else picked->erase(name);
      }
      ImGui::SameLine();
      HintText("%s", FormatBytes(std::filesystem::file_size(file, ec)).c_str());
    }
    ImGui::PopID();
  };
  choice("##r_logs", T("Logs"), &parts.logs, &parts.picked_logs, logs,
         T("The last game's and launcher's"), nullptr);
  choice("##r_traces", T("Frame traces"), &parts.traces, &parts.picked_traces, traces,
         T("The newest, for problems with the picture"), nullptr);
  part("##r_save", T("Your save"), &parts.save, T("For problems with progress or loading"));
  ImGui::Spacing();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(T("Detailed logs"));
  LabelGap(label_w);
  ImGui::BeginDisabled(SetElsewhere("log_level"));
  if (ImGui::Checkbox("##r_detailed_logs", &settings_.detailed_logs)) {
    ApplyDetailedLogs(settings_.detailed_logs);
    SaveSettings();
  }
  ImGui::EndDisabled();
  HintBeside(T("Turn on, make the problem happen again, then make the report. Turn it off "
               "afterwards: the logs get much larger."),
             label_w, 200 * scale);

  ImGui::Spacing();
  const bool running = report_job_.state == ReportJob::kRunning;
  ImGui::BeginDisabled(running);
  if (ImGui::Button(T("Make the report"))) {
    if (parts.save && !saves_scanned_) ScanSaves();
    std::vector<ZipEntry> entries;
    if (parts.system) {
      entries.push_back({"system.txt", {}, SystemReportText()});
      AddGameCheck(entries);
    }
    if (parts.settings && std::filesystem::is_regular_file(settings_path_)) {
      entries.push_back({"launcher.cfg", settings_path_, {}});
    }
    auto wanted = [](int mode, const std::set<std::string>& picked,
                     const std::filesystem::path& file, bool newest) {
      switch (mode) {
        case ReportParts::kLast: return newest;
        case ReportParts::kAll: return true;
        case ReportParts::kCustom: return picked.count(file.filename().string()) != 0;
        default: return false;
      }
    };
    bool newest_game = true, newest_launcher = true;
    for (const auto& log : logs) {
      bool& newest = IsGameLog(log) ? newest_game : newest_launcher;
      const bool take = wanted(parts.logs, parts.picked_logs, log, newest);
      newest = false;
      if (take) entries.push_back({"logs/" + log.filename().string(), log, {}});
    }
    bool first_trace = true;
    for (const auto& trace : traces) {
      if (wanted(parts.traces, parts.picked_traces, trace, first_trace)) {
        entries.push_back({"traces/" + trace.filename().string(), trace, {}});
        std::filesystem::path picture = trace;
        picture.replace_extension(".png");
        if (std::filesystem::is_regular_file(picture)) {
          entries.push_back({"traces/" + picture.filename().string(), picture, {}});
        }
      }
      first_trace = false;
    }
    if (parts.save) {
      for (const auto& profile : profiles_) {
        for (const auto& save : profile.saves) {
          std::error_code ec;
          for (const auto& entry : std::filesystem::recursive_directory_iterator(save.path, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const auto relative = std::filesystem::relative(entry.path(), save.path, ec);
            entries.push_back({"save/" + profile.xuid + "/" + save.name + "/" +
                                   relative.generic_string(),
                               entry.path(), {}});
          }
          if (std::filesystem::is_regular_file(save.header, ec)) {
            entries.push_back({"save/" + profile.xuid + "/" + save.header.filename().string(),
                               save.header, {}});
          }
        }
      }
    }
    StartReportZip(std::move(entries));
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (running) {
    HintText("%s", T("Writing the report..."));
  } else if (report_job_.state != ReportJob::kIdle) {
    std::filesystem::path zip;
    std::string message;
    {
      std::lock_guard<std::mutex> lock(report_job_.mutex);
      zip = report_job_.zip;
      message = report_job_.message;
    }
    if (zip.empty()) {
      HintText("%s %s", T("Could not write the report:"), message.c_str());
    } else {
      ImGui::PushTextWrapPos(0);
      ImGui::Text("%s (%s)", zip.filename().string().c_str(), message.c_str());
      ImGui::PopTextWrapPos();
      if (ImGui::Button((std::string(T("Open the folder")) + "##report").c_str())) {
        OpenFolder(zip.parent_path());
      }
    }
  }
}

void LauncherDialog::DrawSaves(float scale) {
  if (!saves_scanned_) ScanSaves();
  if (!achievements_loaded_) LoadAchievements();
  const float label_w = StackedColumn(200 * scale, 400 * scale);
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };
  auto open_folder = [&](const std::filesystem::path& folder) {
    if (!OpenFolder(folder)) save_message_ = T("Could not run xdg-open.");
  };

  if (!ImGui::BeginTabBar("##saves_tabs")) return;
  auto tab = [&](const char* name, int index) {
    const ImGuiTabItemFlags flags =
        saves_tab_request_ == index ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    page_tabs_.push_back(index);
    if (!ImGui::BeginTabItem(name, nullptr, flags)) return false;
    page_tab_shown_ = index;
    if (saves_tab_request_ < 0 || saves_tab_request_ == index) FocusPanelHere();
    if (saves_tab_request_ == index) saves_tab_request_ = -1;
    saves_tab_shown_ = index;
    ImGui::Spacing();
    return true;
  };
  // Saves: the list of saves (save_slots.h), the one in use first, and
  // adding one from elsewhere.
  const bool can_switch = !game_.Running() && !OverGame();
  auto import_section = [&] {
    SubHeading(HeadingFont(), T("Missing your save?"), scale);
    ImGui::PushTextWrapPos(0);
    HintText("%s", T("Add one from another computer, an older version or Xenia: pick or drop its "
                     "folder or SAVEDATA.DAT here. It becomes the save in use; the others stay "
                     "in the list."));
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(!can_switch);
    // Under the text it explains, as Folders' Browse buttons.
    ImGui::Spacing();
    if (ImGui::Button(T("Add a save..."))) Pick(PickFor::kSaveImport);
    ImGui::Spacing();
    for (const auto& file : other_saves_) {
      ImGui::PushID(file.string().c_str());
      label(T("Found elsewhere"));
      ImGui::PushTextWrapPos(0);
      std::error_code ec;
      ImGui::TextUnformatted(
          (file.string() + "  (" + FormatTime(std::filesystem::last_write_time(file, ec)) + ")").c_str());
      ImGui::PopTextWrapPos();
      ColumnX(label_w);
      if (ImGui::Button(T("Add to the list"))) ImportSaveFrom(file);
      ImGui::PopID();
    }
    ImGui::EndDisabled();
  };
  auto info = [&] {
  ImGui::PushTextWrapPos(0);
  HintText("%s %s", T("The game keeps one save with all your progress and loads it by itself."),
           T("Saves added here wait in the list; switch to one to play it."));
  if (!can_switch) HintText("%s", T("Close the game first: it would save over the imported one."));
  ImGui::PopTextWrapPos();
  if (!save_message_.empty()) ImGui::TextUnformatted(save_message_.c_str());

  if (slots_.empty()) {
    SubHeading(HeadingFont(), T("Saved games"), scale);
    ImGui::TextWrapped("%s", T("No saves yet. The game makes one when you start a new game."));
    label(T("Folder"));
    ImGui::TextUnformatted(platform::FilesDir().string().c_str());
    ColumnX(label_w);
    if (ImGui::Button(T("Open the folder"))) open_folder(platform::FilesDir());
    import_section();
    return;
  }

  for (size_t i = 0; i < slots_.size(); ++i) {
    const SlotView& view = slots_[i];
    const SaveSlot& slot = view.slot;
    ImGui::PushID(int(i));
    SubHeading(HeadingFont(),
               (std::to_string(slot.number) + ". " + (slot.active ? T("In use") : T("Saved game"))).c_str(),
               scale);
    label(T("From"));
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(slot.source.empty() ? T("This computer") : slot.source.c_str());
    ImGui::PopTextWrapPos();
    label(T("Last saved"));
    ImGui::TextUnformatted(view.modified.empty() ? T("No save yet") : view.modified.c_str());
    if (!view.modified.empty()) {
      label(T("Size"));
      ImGui::TextUnformatted(FormatBytes(view.bytes).c_str());
    }
    if (view.has_progress) {
      const auto [cleared, total] = StoryCleared(view.progress);
      if (total) {
        label(T("Episodes"));
        char text[96];
        std::snprintf(text, sizeof(text), T("%d of %d episodes cleared"), cleared, total);
        ProgressBarText(float(cleared) / float(total), ImGui::GetFrameHeight(), text);
      }
    }
    if (!achievements_.empty()) {
      label(T("Achievements"));
      ImGui::Text("%d / %d", view.unlocked, int(achievements_.size()));
    }
    ImGui::Spacing();
    ColumnX(label_w);
    if (!slot.active) {
      ImGui::BeginDisabled(!can_switch);
      if (ImGui::Button(T("Use this save"))) {
        const std::string error = UseSaveSlot(platform::FilesDir(), slot.id);
        save_message_ = error.empty() ? std::string(T("Switched saves.")) : error;
        saves_scanned_ = false;
        achievements_loaded_ = false;
      }
      ImGui::EndDisabled();
      ImGui::SameLine();
    }
    if (view.has_progress && ImGui::Button(T("Progress"))) {
      progress_slot_ = slot.active ? std::string() : slot.id;
      saves_tab_request_ = kSavesProgress;
    }
    if (view.has_progress) ImGui::SameLine();
    if (ImGui::Button(T("Open the folder"))) open_folder(view.slot.save.parent_path());
    ImGui::SameLine();
    // Deleting needs a second click; it can't be undone.
    ImGui::BeginDisabled(slot.active && !can_switch);
    const std::string key = "delete:" + slot.save.string();
    const bool armed = confirm_ == key;
    if (armed) ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    const bool clicked = ImGui::Button(
        (std::string(armed ? T("Click again to delete it for good") : T("Delete")) + "##delete").c_str());
    if (armed) ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (clicked && !armed) {
      confirm_ = key;
    } else if (clicked) {
      confirm_.clear();
      std::string error;
      if (slot.active) {
        // The save itself (the game starts over); the slot stays, empty.
        std::error_code ec;
        const auto folder = slot.save.parent_path();
        std::filesystem::remove_all(folder, ec);
        if (!ec) {
          std::filesystem::remove(folder.parent_path().parent_path() / "Headers" / "00000001" /
                                      (folder.filename().string() + ".header"),
                                  ec);
        }
        if (ec) error = T("Could not delete the save.");
      } else {
        error = DeleteSaveSlot(platform::FilesDir(), slot.id);
      }
      save_message_ = error.empty() ? std::string(T("Save deleted.")) : error;
      saves_scanned_ = false;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", slot.active ? T("The game starts over from the beginning")
                                          : T("Removes it from the list"));
    }
    ImGui::PopID();
  }
  import_section();
  };
  // Where the game is and where its files go.
  if (tab(T("Folders"), kSavesFolders)) {
    if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) {
      // The Files folder first: the disc image is extracted into it. In a
      // narrow window the fields go under their labels, at full width.
      const float column = StackedColumn(label_w, 460 * scale);
      DrawFilesFolder(column, scale);
      ImGui::Spacing();
      ImGui::Spacing();
      DrawGameFolder(column, scale);
    }
    ImGui::EndChild();
    ImGui::EndTabItem();
  }
  // The add-ons (Xbox LIVE Marketplace packages).
  if (tab(T("DLC"), kSavesDlc)) {
    if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) DrawDlc(scale);
    ImGui::EndChild();
    ImGui::EndTabItem();
  }
  // The other files the game keeps: the shader cache and the logs.
  if (tab(T("Shaders"), kSavesShaders)) {
    if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) DrawShaders(scale);
    ImGui::EndChild();
    ImGui::EndTabItem();
  }
  if (tab(T("Saves"), kSavesInfo)) {
    // The contents scroll under the tab bar, which stays put.
    if (ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened)) info();
    ImGui::EndChild();
    ImGui::EndTabItem();
  }
  // Progress: the story (episodes, ranks) of each save.
  if (tab(T("Progress"), kSavesProgress)) {
    ImGui::BeginChild("##tab_body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
    // The slot chosen (Saves > Progress), else the one in use.
    const SlotView* shown = nullptr;
    for (const SlotView& view : slots_) {
      if (view.has_progress && (progress_slot_.empty() ? view.slot.active : view.slot.id == progress_slot_)) {
        shown = &view;
      }
    }
    if (!shown) progress_slot_.clear();
    int with_progress = 0;
    for (const SlotView& view : slots_) with_progress += view.has_progress;
    if (with_progress > 1) {
      label(T("Saved games"));
      if (SlotCombo("##progress_slot", &progress_slot_, true)) {
        shown = nullptr;
        for (const SlotView& view : slots_) {
          if (progress_slot_.empty() ? view.slot.active : view.slot.id == progress_slot_) shown = &view;
        }
      }
      ImGui::Spacing();
    }
    const bool any = shown != nullptr;
    if (shown) DrawStory(shown->progress, label_w, scale);
    if (!any) {
      ImGui::TextWrapped("%s", T("No saves yet. The game makes one when you start a new game."));
    }
    ImGui::EndChild();
    ImGui::EndTabItem();
  }
  ImGui::EndTabBar();
}

std::string LauncherDialog::SlotName(const SlotView& view) const {
  // "1. In use (2026-12-04 19:07)": the game's fonts have no '#' or '·'.
  return std::to_string(view.slot.number) + ". " + (view.slot.active ? T("In use") : T("Saved game")) +
         " (" + (view.modified.empty() ? T("No save yet") : view.modified) + ")";
}

bool LauncherDialog::SlotCombo(const char* id, std::string* chosen, bool with_progress) {
  const SlotView* shown = nullptr;
  for (const SlotView& view : slots_) {
    if (chosen->empty() ? view.slot.active : view.slot.id == *chosen) shown = &view;
  }
  bool changed = false;
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo(id, shown ? SlotName(*shown).c_str() : "")) {
    for (const SlotView& view : slots_) {
      if (with_progress && !view.has_progress) continue;
      if (ImGui::Selectable((SlotName(view) + "##" + view.slot.id).c_str(), &view == shown)) {
        *chosen = view.slot.active ? std::string() : view.slot.id;
        changed = true;
      }
      if (&view == shown) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  return changed;
}

void LauncherDialog::DrawStory(const SaveSummary& progress, float label_w, float scale) {
  if (GameDataValid() && episodes_language_ != settings_.language) {
    episodes_ = ReadEpisodes(settings_.game_data, settings_.language);
    episodes_language_ = settings_.language;
  }
  auto record_of = [&](int id) -> const StoryRecord* {
    for (const auto& r : progress.stories) {
      if (r.id == id) return &r;
    }
    return nullptr;
  };
  auto label = [&](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    LabelGap(label_w);
  };
  static const char* const kDifficulty[kDifficultyCount] = {"Easy", "Normal", "Hard"};

  SubHeading(HeadingFont(), T("Story"), scale);
  // The hidden True Episode 18 (18_B) only counts once it is reached.
  int total = 0, cleared = 0;
  for (const auto& e : episodes_) {
    const StoryRecord* r = record_of(e.id);
    if (e.number.ends_with("_B") && !(r && r->Reached())) continue;
    ++total;
    cleared += r && r->Cleared();
  }
  if (total) {
    label(T("Episodes"));
    char text[96];
    std::snprintf(text, sizeof(text), T("%d of %d episodes cleared"), cleared, total);
    ProgressBarText(float(cleared) / float(total), ImGui::GetFrameHeight(), text);
  }
  if (progress.difficulty >= 0) {
    label(T("Difficulty"));
    ImGui::TextUnformatted(T(kDifficulty[progress.difficulty]));
  }
  label(T("Battle points"));
  ImGui::Text("%d", progress.battle_points);
  label(T("Enemies defeated"));
  ImGui::Text("%d", progress.enemies_defeated);
  if (episodes_.empty()) {
    HintText("%s", T("Set the game folder in Game data > Folders to see the episodes."));
    return;
  }

  ImGui::Spacing();
  // The chapter-select art, once the asset job has extracted it.
  if (!chapter_art_loaded_ && !asset_job_.running) {
    chapter_art_.clear();
    std::vector<int> ids;
    for (const auto& e : episodes_) ids.push_back(e.id);
    for (const auto& r : progress.stories) ids.push_back(r.id);
    const auto dir = ChapterArtDir();
    for (int id : ids) {
      if (chapter_art_.count(id)) continue;
      ChapterArt art;
      art.picture = LoadImage(dir / ChapterArtName("picture", id));
      if (art.picture.texture) chapter_art_[id] = std::move(art);
    }
    chapter_art_loaded_ = true;
  }
  // As the achievements list: a card per episode, its round picture on the
  // left; the number and title, then the rank on each difficulty.
  const float avail = ImGui::GetContentRegionAvail().x - 6 * scale;
  const bool narrow = avail < 560 * scale;
  const float box = (narrow ? 60 : 76) * scale, pad = (narrow ? 8 : 10) * scale;
  const float gap = (narrow ? 10 : 14) * scale;
  const float name_size = 20.0f * scale, body_size = ImGui::GetFontSize();
  const float line = ImGui::GetTextLineHeight();
  const ImVec4 locked_card(1.0f, 0.97f, 0.88f, 0.08f);
  const ImVec4 hint_color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
  ImDrawList* draw = ImGui::GetWindowDrawList();
  auto heading = [&](const std::string& text) {
    ImGui::Spacing();
    HintText("%s", text.c_str());
  };
  auto card = [&](int id, const std::string& number, const std::string& title, const StoryRecord* r) {
    const bool cleared = r && r->Cleared();
    const auto art_it = chapter_art_.find(id);
    const ChapterArt* art = art_it == chapter_art_.end() ? nullptr : &art_it->second;
    const bool picture = art && art->picture.texture;
    const float text_x = picture ? pad + box + gap : pad + 4 * scale;
    const float text_w = std::max(avail - text_x - pad, 40 * scale);
    const std::string heading_text = number.empty() ? title : number + "   " + title;
    // "Easy A   Normal S   Hard -": each on its own line when they don't fit.
    std::vector<std::string> ranks;
    for (int d = 0; d < kDifficultyCount; ++d) {
      std::string rank = r ? r->rank[d] : std::string();
      for (char& c : rank) c = char(std::toupper(static_cast<unsigned char>(c)));
      ranks.push_back(std::string(T(kDifficulty[d])) + " " + (rank.empty() ? "-" : rank));
    }
    std::string ranks_line;
    for (const auto& r_text : ranks) ranks_line += (ranks_line.empty() ? "" : "     ") + r_text;
    const bool one_line = ImGui::CalcTextSize(ranks_line.c_str()).x <= text_w;
    // The title's lines, split here and drawn one by one, so its height and
    // its drawing can't disagree on where it wraps.
    std::vector<std::string> title_lines;
    ImGui::PushFont(font_, name_size);
    const float title_line_h = ImGui::GetTextLineHeight();
    {
      const char* p = heading_text.c_str();
      const char* end = p + heading_text.size();
      while (p < end) {
        const char* cut = ImGui::GetFont()->CalcWordWrapPosition(name_size, p, end, text_w);
        if (cut <= p) cut = p + 1;
        std::string piece(p, cut);
        while (!piece.empty() && piece.back() == ' ') piece.pop_back();
        title_lines.push_back(piece);
        p = cut;
        while (p < end && *p == ' ') ++p;
      }
    }
    ImGui::PopFont();
    const float title_h = title_line_h * float(std::max<size_t>(title_lines.size(), 1));
    const float ranks_h = one_line ? line : line * kDifficultyCount;
    const float row_h =
        std::max(picture ? box : 0.0f, 2 * scale + title_h + 4 * scale + ranks_h) + 2 * pad;
    const ImVec2 row = ImGui::GetCursorScreenPos();
    const ImVec2 row_end(row.x + avail, row.y + row_h);
    ImGui::Dummy(ImVec2(avail, row_h));
    if (ImGui::IsItemVisible()) {
      draw->AddRectFilled(row, row_end, U32(cleared ? kUnlockedRow : locked_card), 4 * scale);
      if (picture) {
        const ImVec2 b(row.x + pad, row.y + (row_h - box) * 0.5f);
        draw->AddImage(reinterpret_cast<ImTextureID>(art->picture.texture.get()), b,
                       ImVec2(b.x + box, b.y + box), ImVec2(0, 0), ImVec2(1, 1),
                       U32(ImVec4(1, 1, 1, cleared ? 1.0f : 0.6f)));
      }
      const float x = row.x + text_x;
      float y = row.y + pad + 2 * scale;
      ImGui::PushFont(font_, name_size);
      for (size_t i = 0; i < title_lines.size(); ++i) {
        draw->AddText(ImGui::GetFont(), name_size, ImVec2(x, y + title_line_h * float(i)),
                      U32(cleared ? kPanelText : kPanelTextDim), title_lines[i].c_str());
      }
      ImGui::PopFont();
      y += title_h + 4 * scale;
      // A difficulty with a rank in the text's color, the others dimmed.
      float rx = x;
      for (int d = 0; d < kDifficultyCount; ++d) {
        const bool done = r && !r->rank[d].empty();
        draw->AddText(ImGui::GetFont(), body_size, ImVec2(rx, y), U32(done ? kPanelText : hint_color),
                      ranks[d].c_str());
        if (one_line) {
          rx += ImGui::CalcTextSize((ranks[d] + "     ").c_str()).x;
        } else {
          y += line;
        }
      }
    }
    ImGui::Dummy(ImVec2(0, 8 * scale - ImGui::GetStyle().ItemSpacing.y));
  };
  int part = 0;
  // Only the episodes the player has reached: the titles of later ones are
  // spoilers.
  for (const auto& e : episodes_) {
    const StoryRecord* r = record_of(e.id);
    if (!(r && r->Reached())) continue;
    const bool hidden = e.number.ends_with("_B");
    if (e.part != part) {
      part = e.part;
      static const char* const kRoman[] = {"", "I", "II", "III", "IV"};
      heading(std::string(T("Part")) + " " + (part >= 0 && part < 5 ? kRoman[part] : ""));
    }
    std::string number = e.number.substr(0, e.number.find('_'));
    std::string title = e.title;
    if (hidden) title += std::string(" (") + T("True") + ")";
    card(e.id, number, title, r);
  }
  // Episodes that aren't in the main list (downloadable ones), once reached.
  bool extras = false;
  for (const auto& r : progress.stories) {
    if (!r.Reached()) continue;
    if (std::any_of(episodes_.begin(), episodes_.end(), [&](const EpisodeInfo& e) { return e.id == r.id; })) {
      continue;
    }
    if (!extras) {
      extras = true;
      heading(T("Extra"));
    }
    card(r.id, "", EpisodeTitle(settings_.game_data, settings_.language, r.id), &r);
  }
}

}  // namespace asura::ui
