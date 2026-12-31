#pragma once
// Launcher shown before the game starts (AsuraWrathApp::OnFinalizePaths), in
// a window: a sidebar (Controls, Achievements, Saves, Settings, About,
// Play) and a content panel, in the language chosen in Settings
// (launcher_text.h). Settings are kept in launcher.cfg next to the launcher (LauncherSettings::Locate) and applied at startup
// as defaults, so command-line flags and the config TOML still win.
//
// Text uses the game's fonts when they were extracted (MediumFont.awf,
// TitleFont.awf; see ui/game_font.h).
// Optional art (found by GameUiFile, e.g. the repository's assets/ui):
//   logo.png            the game's logo at the top of the sidebar, instead of
//                       the title text (launcher_logo.png also works)
//   launcher_background.png  behind the content panel, nine-sliced (its frame
//                       keeps its proportions; content goes in the inner panel)
//   menu_button.png     sidebar buttons, tiled horizontally
//   launcher_title.png  art at the top of the sidebar, under the logo
// Skip it with --launcher=false (also skipped for scripted test runs).

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <imgui.h>
#include <rex/system/achievement_manager.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/style.h>
#include <rex/ui/window_listener.h>

#include "../game/graphics_effects.h"
#include "../platform/platform.h"
#include "backup.h"
#include "controller_setup.h"
#include "report_bundle.h"
#include "dlc.h"
#include "save_data.h"
#include "save_slots.h"

struct SDL_Gamepad;

namespace rex::input {
struct X_INPUT_GAMEPAD;
}

namespace rex::ui {
class ImmediateDrawer;
class ImmediateTexture;
class Window;
}  // namespace rex::ui

namespace asura::ui {

// How the game's 16:9 image fills a screen of another shape (ultrawide).
// Widescreen: the 3D view is widened to the window and the HUD laid out for
// it (game/camera.h, mantra hud_layout.h).
enum class AspectMode { kFit, kFill, kStretch, kWidescreen };

struct LauncherSettings {
  int gpu = -1;  // vulkan_device, -1 = automatic
  bool vsync = true;
  bool fullscreen = true;
  bool exclusive = false;  // fullscreen switches the display mode (window size) instead of borderless
  int monitor = 0;         // 1-based, 0 = the default one
  bool keyboard = false;  // mnk_mode
  AspectMode aspect = AspectMode::kWidescreen;
  // Widescreen: the HUD's area, its edge pieces kept at its edges (kHudAreas).
  int hud_area = 2;  // 16:9
  // Widescreen: around a movie's 16:9 frame (kMovieSides, mantra_set_movie_sides).
  int movie_sides = 3;  // blur
  int fov = 100;           // field of view, percent of the game's (game::SetCameraFov)
  int camera_shake = 100;  // camera shake, percent of the game's (game::SetCameraShake)
  int screen_padding = 0;  // Android: a black border around the picture, in dp (GameActivity)
  int window_width = 0, window_height = 0;  // windowed size, 0 = default (1280x720)
  uint32_t language = 1;                    // user_language (XLanguage), 1 = English
  bool achievements_grid = false;           // Achievements page: grid instead of list
  std::string game_data;                    // game_data_root, empty = flag / default
  std::string data_folder;                  // where the game's files go (platform::CacheDir), empty = default
  std::string gpu_driver;                   // Android: a custom Vulkan driver (gpu_driver.h), empty = the system's
  std::map<std::string, std::string> binds;  // keybind_* flag -> keys
  std::map<std::string, std::string> pad;    // controller remap: target -> source (pad_remap.h)
  // Settings > Advanced: environment variables for the game (env.NAME=value),
  // for debugging and testing (e.g. MANTRA_GPU_PROFILE=pass). Applied at start.
  std::map<std::string, std::string> env;
  double deadzone_left = 0, deadzone_right = 0;  // stick deadzones, fraction of the range
  int vibration = 100;                       // controller vibration strength, percent
  int pad_backend = 0;                       // controllers through: 0 automatic, 1 SDL, 2 XInput (Windows) (input_backend; input/key_event_pad.h)
  uint32_t button_prompts = 0;               // game/button_prompts.h: 0 Xbox 360, 1 PlayStation 3
  uint16_t menu_button = 0x0400;             // controller buttons for the in-game menu (input::SetMenuButtons): Guide
  uint16_t trace_button = 0x0020 | 0x0010;   // controller buttons that trace the next frame (input::SetTraceButtons): Back+Start
  bool menu_back_twice = false;              // Android: Back opens the in-game menu on a second press (GameActivity)
  bool show_fps = false;                     // frame rate counter on screen
  int fps_corner = 0;                        // 0 top left, 1 top right, 2 bottom left, 3 bottom right
  int fps_cap = 30;                          // frame rate limit, 30 = the game's, 0 = unlimited
  bool skip_intro = false;                   // skip the logos and the autosave notice at start
  bool skip_launcher = false;                // Play at once on start (Esc in game opens the launcher)
  bool discord_status = false;               // Discord shows where the player is (ui/discord_presence.h)
  bool no_letterbox = false;                 // realtime cutscenes without black bars (game/cutscene_bars.h)
  bool smooth_cutscenes = true;              // even cutscene camera motion above 30 fps (game/matinee_curves.h)
  bool native_hud = true;                    // HUD at full resolution below 1x render scale (MANTRA_NATIVE_HUD)
  bool fxaa = false;                         // FXAA on the presented frame (MANTRA_FXAA, mantra_set_fxaa)
  bool msaa = true;                          // the game's MSAA; off: one sample per pixel (MANTRA_MSAA)
  int render_path = 0;                       // 0 by driver, 1 classic render passes, 2 dynamic rendering (MANTRA_FORCE_RENDER_PASS)
  bool no_compression = false;               // experimental: no driver compression on shared-format targets (MANTRA_NO_COMPRESSION)
  bool native_video = true;                  // decode the Bink movies with FFmpeg (game/bink_native.h)
  bool dlc_shaders = false;                  // Game data > DLC: add a DLC's shaders to the cache once it's added
  game::GraphicsOptions graphics;            // Settings > Graphics: quality_<key>=, fx_<key>= (game/graphics_effects.h)
  bool detailed_logs = false;                // Report an issue > Logs: log_level debug, for bug reports
  bool log_files = true;                     // Report an issue > Logs: off = no log files (memory/console only)
  uint32_t turbo = 0;                        // Turbo: held controls repeat (bit = PadControl)
  bool hide_cursor = true;                   // mouse cursor hides while it isn't moving, in game
  bool touch_menus = false;                  // Android: taps and swipes drive the game's menus (off: the touch controls do)
  std::string pad_cursor = "game";           // the launcher's controller cursor: game, ring, arrow (launcher_nav.h)
  int pad_cursor_speed = 100;                // its cursor's speed, % (100: across the window in ~2 s)
  int pad_cursor_size = 100;                 // its cursor's size, % (50..250)
  bool mute_background = false;              // no sound while the window isn't focused
  bool pause_background = true;              // the game waits while the window isn't focused (Android: the app in the background)
  bool live_apply = false;                   // in game: changes apply as they're made, not on Resume
  // Internal resolution, % of the game's 1280x720 (5..400, steps of 5): the
  // width's, and the height's too unless render_scale_y is set (> 0: Separate
  // width and height).
  int render_scale = 100;
  int render_scale_y = 0;
  // A size typed in pixels (launcher.cfg render_size=WxH; 0: from the %s
  // above, which then only show it rounded). Rendered at exactly that size.
  int render_px_w = 0, render_px_h = 0;
  // The presented frame enlarged by whole multiples only (2x, 3x...), black
  // around (mantra_set_integer_scaling).
  bool integer_scaling = false;
  // Below 100%: how the picture is enlarged (kUpscalers, mantra_set_upscaler's
  // order) and FSR 1 sharpening after it, 0 (off) to 100.
  int upscaler = 0;
  int sharpness = 0;
  // Texture resolution: 0 auto (1/2 on GPUs that can't sample BC textures,
  // most phones), 1 full, 2 1/2, 3 1/4, 4 1/8 (MANTRA_TEXTURE_RESOLUTION).
  int texture_resolution = 0;
  bool toasts = true;                        // achievement pop-ups
  // 0 top left, 1 top, 2 top right, 3 left, 4 right, 5 bottom left, 6 bottom,
  // 7 bottom right (toast_position; the older toast_corner is read too).
  int toast_position = 7;
#ifdef __ANDROID__
  int toast_size = 140;                      // percent; larger on phones' small screens
#else
  int toast_size = 100;                      // percent of the 300x70 (at 720p) toast
#endif
  double toast_seconds = 4.5;                // how long each pop-up stays
  // Settings > Frame traces.
  bool trace_picture = true;                 // save the traced frame as <trace>.png
  bool trace_notice = true;                  // "Frame N traced" over the game
  int trace_notice_position = 1;             // 0..2 top left/centre/right, 3..5 bottom
  // The launcher's own size, % of what fits the window (the − / + under the logo).
  int ui_zoom = 100;                         // 50..200, steps of 10
  // Settings > System > Theme: launcher_theme.h's Id().
  std::string theme = "parchment";

  static std::filesystem::path PathIn(const std::filesystem::path& user_data_root);
  // Where launcher.cfg lives: next to the launcher (platform::LauncherDir())
  // when that folder is writable, else in the SDK user folder. One in the user
  // folder from an earlier version moves next to the launcher.
  // $ASURA_LAUNCHER_CONFIG (a file) wins, for test runs.
  static std::filesystem::path Locate(const std::filesystem::path& user_data_root);
  bool Load(const std::filesystem::path& path);  // false if missing
  bool Save(const std::filesystem::path& path) const;
  std::string Serialize() const;  // the file's text (Save)
};

// Imported settings that stop the launcher from starting (a file from a newer
// version, say) must not leave it unusable. An import keeps the settings it
// replaces (<launcher.cfg>.before-import) and leaves <launcher.cfg>.import-check
// ("1": running with them, not known to work yet). A few seconds of the
// launcher running (after the import, or after a start) drop both
// (StartedWithSettings). A start that still finds the check file puts the
// previous settings back: the run before ended (crashed) too soon. Android's
// LauncherActivity does the same with the same files.
void KeepSettingsBeforeImport(const std::filesystem::path& settings);
// At start, before the settings are read: true when the previous ones were put back.
bool RestoreSettingsIfImportFailed(const std::filesystem::path& settings);
void StartedWithSettings(const std::filesystem::path& settings);

// Applies the settings to flags nothing else set (command line, environment,
// config TOML). Call before the GPU plugin is set up (OnPreSetup).
void ApplyLauncherDefaults(const LauncherSettings& settings);
// The controller remap in the settings.
std::array<uint8_t, 16> PadMapFrom(const LauncherSettings& settings);
// Opens the window (not fullscreen) for the launcher, unless the fullscreen
// flag was set elsewhere. Call after ApplyLauncherDefaults.
void UseWindowForLauncher();
// The game window's size in pixels, as it changes (AsuraWrathApp's window
// watcher): for how mantra shows the frame (stretched, movies' bars).
void SetGameWindowSize(uint32_t width, uint32_t height);
// After Play: applies the window settings (size, fullscreen, aspect) live.
void ApplyWindowSettings(const LauncherSettings& settings);
// While the game runs (the launcher opened with Esc): the settings that can
// change without a restart (keys, controller, pop-ups); the window ones go
// through ApplyWindowSettings.
void ApplyLiveSettings(const LauncherSettings& settings);
// The game window's size (physical pixels), from the app while the game runs:
// widescreen follows the window's shape. Any thread.
void SetGameWindowSize(uint32_t width, uint32_t height);
// Settings that only apply when the game starts over (GPU, present mode,
// cropping).
// Whether the shader cache works with the given settings.
enum class ShaderCacheFit { kReady, kMissing, kOutdated };
ShaderCacheFit ShaderCacheFitFor(const LauncherSettings& s);
// The render scale mantra uses, as a factor (1 = the game's 1280x720): the
// width's and the height's.
double RenderScale(const LauncherSettings& s);
double RenderScaleY(const LauncherSettings& s);
// Render resolution height % (render_scale_y, or the width's when not set apart).
int RenderScaleYPercent(const LauncherSettings& s);
bool NeedsRestart(const LauncherSettings& before, const LauncherSettings& after);
// Settings > Advanced: sets the variables in this process (the game Play
// starts inherits them). One removed since the last call gets back the value
// it had before (the shell's, or none).
void ApplyEnvironment(const LauncherSettings& settings);
// Settings > System > Start the game directly: the game can start without
// the launcher (game folder set, shader cache ready or no tool to build it).
bool CanStartDirectly(const LauncherSettings& settings);
// A variable name the environment takes: letters, digits, _ (not first a digit).
bool ValidEnvName(const std::string& name);
// NAME=value lines (env.txt, a shell's export lines; # comments) into `env`,
// replacing the same names. Returns how many it read.
size_t ParseEnvText(const std::string& text, std::map<std::string, std::string>& env);
// The variables as NAME=value lines.
std::string EnvText(const std::map<std::string, std::string>& env);

// Turns the SDK's green ImGui accents (all overlays) orange.
void ApplyOrangeAccent(ImGuiStyle& imgui_style, rex::ui::Style& ui_style);

// mantra's shader cache location (MANTRA_SHADER_CACHE or the XDG cache).
std::filesystem::path ShaderCachePath();
// Shaders the game patched at runtime, kept by mantra for the next cache
// build (<cache dir>/shader_dumps; plus the repository's out/mantra_dumps).
std::vector<std::filesystem::path> ShaderDumpDirs();
// How many of those are newer than the cache (a rebuild adds them).
size_t ShadersNotInCache();

// The log folder and this process's log file (the app sets them once logging
// is up). The game started by Play logs next to it: <name>.game.log.
void SetLogLocation(const std::filesystem::path& dir, const std::filesystem::path& file);
std::filesystem::path LogDirectory();
const std::filesystem::path& LogFile();
// Where mantra writes each traced frame (MANTRA_TRACE_DIR): one set in the
// shell, else <Files folder>/traces.
std::filesystem::path TraceDirectory();
// Report an issue > Logs > Detailed logs: log_level debug, unless something else
// set log_level. Off, the gpu category (Vulkan loader/driver chatter) only
// logs warnings and errors; on, it logs debug messages too.
void ApplyDetailedLogs(bool on);
// Makes mantra trace the next frame into a file in TraceDirectory(): creates
// the MANTRA_TRACE_TRIGGER file (Report an issue > Traces, the bind_trace key).
bool RequestTrace();
// A trace this process asked for, or any not yet picked up, isn't done yet.
bool TracePending();
// Written by mantra when a traced frame ends: its number.
std::filesystem::path TraceDoneFile();
// Whether the game's UI fonts were found (else ImGui's font is used).
bool HaveGameFonts();

class LauncherDialog : public rex::ui::ImGuiDialog,
                       public rex::ui::WindowListener,
                       public rex::ui::WindowInputListener {
 public:
  // Play starts the game as a separate process (this executable with
  // --launcher=false, in its own window) and becomes Stop while it runs.
  LauncherDialog(rex::ui::ImGuiDrawer* drawer, rex::ui::ImmediateDrawer* immediate_drawer,
                 rex::ui::Window* window, ImFont* font, ImFont* title_font,
                 LauncherSettings settings,
                 std::filesystem::path settings_path, std::filesystem::path user_data_root,
                 std::function<void(std::function<void()>)> call_in_ui_thread_deferred,
                 std::function<void()> on_relaunch);
  ~LauncherDialog() override;

  // Opened over the game (Esc, in the game's process; it waits meanwhile): Play becomes
  // Resume, or Restart when `needs_restart` says a change needs one.
  // `on_resume` (restart = the player chose Restart) runs on the UI thread
  // after the frame with the click; the launcher is detached by then and may
  // be destroyed by it.
  // RestoreSettingsIfImportFailed put the previous settings back: says so.
  void NoteSettingsPutBack();
  // `on_change` (optional): with live_apply, the settings each time they
  // change (those needing a restart still wait for one), on the UI thread.
  void SetInGame(std::function<bool(const LauncherSettings&)> needs_restart,
                 std::function<void(const LauncherSettings&, bool restart)> on_resume,
                 std::function<void(const LauncherSettings&)> on_change = {});
  // Where the game can't run as another process (Android): Play calls
  // `play` with the chosen settings instead, on the UI thread after the frame
  // with the click; the launcher is detached by then and may be destroyed.
  void SetPlayInThisProcess(std::function<void(const LauncherSettings&)> play) {
    play_here_ = std::move(play);
  }
  // Settings > System > Start the game directly when the game couldn't
  // start at once (CanStartDirectly): Play is pressed on the first frame
  // (it asks for the folder or builds the shader cache, then starts it).
  void PlayAtStart() { play_at_start_ = true; }
  // Esc / Android's Back: closes what is on top (a key being rebound, the
  // drawer, a confirmation), else, in game, resumes like Resume (changes that
  // need a restart wait for the next start). Nothing on the launcher's own
  // first page.
  void Back();
  // Controls > Controller: listening for a controller button to bind.
  bool CapturingPad() const { return pad_capture_ >= 0; }
  // The Achievements page (F7 in game, bind_achievements), and whether it's
  // the one showing.
  void ShowAchievements();
  bool ShowingAchievements() const { return page_ == Page::kAchievements; }
  // The game Play started (another process) is running.
  bool PlayRunning() const { return game_.Running(); }

  // WindowListener / WindowInputListener.
  void OnFileDrop(rex::ui::FileDropEvent& e) override;
  void OnKeyDown(rex::ui::KeyEvent& e) override;

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  enum class Page { kSaves, kControls, kAchievements, kSettings, kReport, kAbout };
  // A page of the launcher: its title (the sidebar's too), how it's drawn and
  // which tab LB / RB asked for. Pages() lists them in the sidebar's order.
  class LauncherPage {
   public:
    virtual ~LauncherPage() = default;
    virtual Page Id() const = 0;
    virtual const char* Title() const = 0;  // English; T() translates
    // With tabs, the cursor goes into the page from its tab; else at once.
    virtual bool Tabbed() const = 0;
    virtual void Draw(LauncherDialog& dialog, float scale) const = 0;
    virtual void RequestTab(LauncherDialog& dialog, int tab) const = 0;
  };
  class DialogPage;
  static const std::vector<const LauncherPage*>& Pages();
  const LauncherPage& CurrentPage() const;
  struct Image {
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    float width = 0, height = 0;
    // The visible (non-transparent) part, in UVs.
    ImVec2 uv0{0, 0}, uv1{1, 1};
  };
  struct GpuInfo {
    std::string name;
    std::string driver;  // e.g. "NVIDIA 580.95.05", "Intel open-source Mesa driver Mesa 25.2.3"
    std::string vulkan;  // the device's Vulkan version
    // Features the game works around (Mali): "geometry shaders, ..."; empty
    // when it has them all.
    std::string missing;
    // What the Automatic choices pick on this GPU (Settings > Display,
    // Enhancements): mantra's rendering path and texture resolution.
    bool intel_windows = false;      // VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS
    bool dynamic_rendering = false;  // Vulkan 1.3 or VK_KHR_dynamic_rendering
    bool bc_textures = true;         // samples BC1-BC5 (else decoded, lowered when short)
  };
  struct Achievement {
    uint32_t id = 0, gamerscore = 0;
    std::string name, description, locked_description;
    Image icon;
    uint64_t unlocked_filetime = 0;  // 0 = locked
  };

  // A child process (mantra_shadergen) run in the background.
  struct ShaderBuild {
    enum State { kIdle, kRunning, kDone, kFailed, kStopped };
    std::atomic<int> state{kIdle};
    platform::Process process;
    std::thread reader;
    std::filesystem::path out;  // the cache being built (<out>.stop asks it to stop)
    bool stopping = false;      // RequestStop called (UI thread)
    std::chrono::steady_clock::time_point stop_requested;
    std::mutex mutex;
    std::string last_line;  // under mutex
    std::atomic<int> done{0}, total{0};  // shaders translated ("translated N/M" lines)
    std::atomic<int> read{0}, packages{0};  // game packages read ("read N/M packages")
    // update: keep the shaders `out` already has, translate only new ones.
    void Start(const std::filesystem::path& tool, const std::filesystem::path& game,
               const std::filesystem::path& out, const std::vector<std::filesystem::path>& dumps,
               bool update = false, bool fresh = false);
    // Asks it to stop (it saves its progress, for the next build to continue).
    void RequestStop();
    // Kills it if a requested stop takes too long; every frame.
    void Tick();
    // Stops it and waits (closing the launcher).
    void Stop();
    std::string Line();
  };
  // One per process, never destroyed: in the game, the launcher over it
  // (Esc) is made again each time, and a translation started there keeps
  // going after Resume (it stops with the game: --parent).
  static ShaderBuild& SharedShaderBuild();

  // Copies the game files out of a disc image in the background.
  struct IsoExtract {
    enum State { kIdle, kRunning, kDone, kFailed };
    std::atomic<int> state{kIdle};
    std::atomic<bool> cancel{false};
    std::atomic<uint64_t> done_bytes{0}, total_bytes{0};
    std::thread worker;
    std::mutex mutex;
    std::string message;  // under mutex: current file or the error
    std::filesystem::path out;
    void Start(const std::filesystem::path& iso, const std::filesystem::path& out);
    void Stop();
    std::string Message();
  };

  // Reads game files the launcher shows (UI fonts, achievement list) in the
  // background.
  struct AssetJob {
    std::atomic<bool> running{false}, finished{false};
    std::thread worker;
    std::mutex mutex;
    std::string error;  // under mutex
    void Start(std::filesystem::path game, uint32_t language, bool fonts, bool achievements,
               bool chapters);
    void Join();
  };

  // The save under the user data folder: <profile>/43430817/00000001/<save>/,
  // named by <profile>/43430817/Headers/00000001/<save>.header.
  struct SaveInfo {
    std::string name, display_name;
    std::filesystem::path path, header;
    uint64_t bytes = 0;
    std::string modified;
    std::vector<std::pair<std::string, uint64_t>> files;  // name, size
    bool has_progress = false;
    SaveSummary progress;
  };
  struct ProfileInfo {
    std::string xuid;
    std::vector<SaveInfo> saves;
  };

  Image LoadImage(const std::filesystem::path& path, bool repeat = false);
  // A control's art in the controller test (assets/buttons/<family>, the touch
  // controls' own; Xbox or PlayStation as the button prompts). Null: none.
  const Image* PadArt(int control);
  // A file in the family's art folder (pad_style.h), without .png.
  const Image* PadArtFile(const class PadStyle& style, const char* file);
  // A row's control art (PadArt, the D-pad's arms, kGuideArt), null if none.
  static constexpr int kGuideArt = ControllerSetup::kGuideArt;
  // The Trace row's: a camera (drawn, as Android's ic_camera), no pad art.
  static constexpr int kTraceArt = kGuideArt + 1;
  // A stick's direction (ControllerSetup::kStickArt): the stick's art with an arrow.
  static constexpr int kStickArt = ControllerSetup::kStickArt;
  const Image* PadArtFor(int control);
  // A keyboard key's art (assets/buttons/keyboard/<key>.png), null if none.
  const Image* KeyArt(const std::string& key);
  static float ArtWidth(const Image* image, float height);
  static bool DrawArt(ImDrawList* draw, const Image* image, ImVec2 at, float height, float alpha = 1.0f);
  // A table row's leading art: the control's, in a fixed-width box.
  // Draws a control's art (PadArtFor, kTraceArt) on a dark square backing,
  // side wide, at p (as Android's icon_backing).
  void DrawRowArt(int control, ImVec2 p, float side, float scale);
  // A control's row, as Android's (ControllerSetup.kt Rows): a boxed field
  // the page's width, the control's art (-1 none) and name at the left, its
  // input at the right in the tone given, and (live 0 / 1) a dot lit while
  // held. True: clicked (right-click: ImGui::IsItemClicked after it).
  enum class RowTone { kNormal, kDim, kListening };
  bool BoxRow(const char* id, int control, const char* name, const std::string& value, RowTone tone,
              int live, float scale);
  void RowArt(int control, float scale);
  // A binding's button: the keys' art and the text (Kenney's keys).
  bool KeysButton(const char* id, const std::string& keys, const std::string& text, float scale,
                  ImVec2 size = ImVec2(-1, 0));
  std::map<std::string, Image> pad_art_;  // by file name, loaded once (empty: missing)
  void StartAssetJob();
  void ScanSaves();
  void DrawSaves(float scale);
  void DrawShaders(float scale);  // Game data > Shaders
  void DrawLogs(float scale);     // Report an issue > Logs
  void DrawTraces(float scale);   // Report an issue > Traces
  void DrawTraceButton();         // Report an issue > Report
  void DrawReportBundle(float scale);  // Report an issue > Report
  // One frame traced by mantra: <date>_<time>_frame<N>.log in TraceDirectory().
  struct TraceEntry {
    std::filesystem::path file;
    std::string when;  // from the name: YYYY-MM-DD HH:MM:SS
    uint64_t swap = 0;
    uintmax_t size = 0;
    std::filesystem::path picture;  // <trace>.png, if saved
  };
  std::vector<TraceEntry> traces_;  // newest first
  double traces_checked_at_ = -10.0;
  bool trace_was_pending_ = false;
  void DrawStory(const SaveSummary& progress, float label_w, float scale);
  void DrawSettings(float scale);
  void LoadAchievements();
  // The unlock files the Achievements page shows: the chosen save's.
  std::vector<std::filesystem::path> ShownAchievementFiles();
  // Reset achievements: its confirmation; true once confirmed.
  bool DrawResetAchievementsConfirm(float scale);
  bool reset_achievements_request_ = false;  // its button was clicked: open it
  // Settings' "Show an example": the first achievement (its cached icon), or a placeholder.
  rex::system::AchievementEvent ToastSample();
  void UseDroppedPath(const std::filesystem::path& path);
  // Copies a shared shader cache (.mshc) over the Files folder's one.
  void ImportShaderCache(const std::filesystem::path& path);
  // In game: Quit the game (top right) and its confirmation.
  void DrawQuit(float scale);
  // In game: the confirmation before Restart.
  bool DrawRestartConfirm(float scale);
  void DrawSidebar(const ImVec2& pos, const ImVec2& size, float scale);
  // The launcher's zoom (settings_.ui_zoom), kept and saved; not something
  // Cancel undoes.
  void SetZoom(int percent);
  // − 100% + under the logo; returns its height.
  void DrawZoom(const ImVec2& at, float width, float height, float scale);
  // title_inset: room kept at the band's left (the compact layout's menu
  // button). Returns the top band's height.
  float DrawPanel(const ImVec2& pos, const ImVec2& size, float scale, float title_inset = 0.0f);
  // Narrow or portrait windows: the sidebar becomes a drawer over the panel,
  // opened by a menu button in the panel's top band.
  void DrawCompact(const ImVec2& display, float scale);
  bool MenuButton(const ImVec2& at, float size, float scale);
  bool drawer_open_ = true;        // open at first on the home screen (closed over the game)
  float drawer_t_ = 0.0f;           // 0 closed .. 1 open (slides)
  bool first_layout_ = true;
  bool sidebar_notice_ = false;     // the sidebar shows a notice (last frame)
  void DrawControls(float scale);
  // test: the live view (Controls > Test); else the bindings and sliders.
  void DrawController(float scale, bool test);
  void DrawKeyboard(float scale);
  void DrawControlExtras(float scale);  // Controls > Extras: button prompts, Turbo
  // The first connected controller's raw state (SDL), false if none.
  bool ReadPad(rex::input::X_INPUT_GAMEPAD* out);
  void ClosePad();
  // A controller drives the launcher (ImGui's gamepad navigation; LB/RB
  // change pages, B goes back). Not while Controls listens to it.
  void FeedGamepadNav(ImGuiIO& io);
  void SelectPage(Page page);
  std::vector<SDL_Gamepad*> nav_pads_;  // opened here for the navigation
  bool nav_subsystem_ = false;          // SDL_INIT_GAMEPAD held for it
  uint32_t nav_held_ = 0;               // last frame's buttons (bit = SDL_GamepadButton)
  uint32_t nav_blocked_ = 0;            // held while the menu had no controller: ignored until let go
  // How the controller moves through the launcher (launcher_nav.h).
  std::unique_ptr<class ControllerNav> nav_;
  std::string nav_look_;      // the look it has (Settings::pad_cursor), "" none yet
  Image cursor_art_;          // the game's cursor (ChapterArtDir()/cursor_game.rgba)
  bool cursor_art_loaded_ = false;
  void SetPadSource(int target, int source);
  void DrawAchievements(float scale);
  void DrawSystem(float scale);  // Settings > System
  void DrawAbout(float scale);
  // Report an issue: one .zip with what a bug report needs (each part can be
  // left out), and the frame trace.
  void DrawReport(float scale);
  // Version, OS, GPUs: About's Copy text, in English.
  std::string SystemReportText() const;
  struct ReportParts {
    bool system = true;        // SystemReportText
    bool settings = true;      // launcher.cfg
    enum { kLast, kAll, kNone, kCustom };
    int logs = kLast;    // last: the newest game log and launcher log
    int traces = kLast;  // last: the newest frame trace (and its picture)
    std::set<std::string> picked_logs, picked_traces;  // kCustom: file names
    bool save = false;         // the save folder(s)
  };
  ReportParts report_parts_;
  struct ReportJob {
    enum State { kIdle, kRunning, kDone, kFailed };
    std::atomic<int> state{kIdle};
    std::thread worker;
    std::mutex mutex;
    std::string message;              // under mutex
    std::filesystem::path zip;        // under mutex: the written report
    void Join();
  };
  ReportJob report_job_;
  // Game data > DLC: the add-ons, and the install running in the background.
  struct DlcJob {
    enum State { kIdle, kRunning, kDone, kFailed };
    std::atomic<int> state{kIdle};
    std::thread worker;
    std::mutex mutex;
    std::string message;  // under mutex
    std::string current;  // under mutex: the package being installed
    DlcProgress progress;
    void Join();
  };
  DlcJob dlc_job_;
  std::vector<DlcEntry> dlcs_;
  double dlcs_checked_at_ = -10.0;
  std::string dlc_message_;
  void DrawDlc(float scale);
  // Installs the add-on packages in `path` (a package, or a folder holding
  // packages or extracted ones). False when there are none.
  // After adding DLC: translate its shaders into the existing cache (false
  // when that can't start now: no cache, a build running, the game running).
  bool StartDlcShaderUpdate();
  // `again`: the user confirmed adding again what is already added.
  bool InstallDlc(const std::filesystem::path& path, bool again = false);
  // Installs these (found by FindDlcPackages) in the background.
  void StartDlcInstall(std::vector<std::filesystem::path> packages,
                       std::vector<std::filesystem::path> folders,
                       std::vector<std::filesystem::path> zips);
  // Add-ons kept next to the launcher and not added yet: added on start.
  void AddDlcBesideLauncher();
  bool dlc_beside_checked_ = false;
  bool started_checked_ = false;  // StartedWithSettings, a few seconds after
  double started_at_ = 0;          // the start or an import (ImGui::GetTime())
  // What InstallDlc found already added, waiting for Extract again / Cancel.
  std::filesystem::path dlc_pending_;
  std::vector<std::string> dlc_pending_names_;
  void DrawGameFolder(float label_w, float scale);
  // Game data > Folders: where the game's files go (shader cache, logs...).
  void DrawFilesFolder(float label_w, float scale);
  void SetFilesFolder(const std::filesystem::path& folder);
  // The system's folder or file dialog. SDL answers on its own thread; the
  // pick is applied on the next frame.
  enum class PickFor {
    kGame, kDiscImage, kFiles, kExtractTo, kShaderCache, kDlcPackage, kDlcFolder,
    kSettingsImport, kSaveImport, kBackupExport
  };
  void Pick(PickFor what);
  void ApplyPicked();
  std::mutex picked_mutex_;
  bool picked_ready_ = false;  // under picked_mutex_
  PickFor picked_for_ = PickFor::kGame;
  std::filesystem::path picked_path_;
  std::string picked_error_;
  char files_folder_buffer_[1024] = {};
  std::filesystem::path files_at_start_;  // platform::CacheDir() when the launcher opened
  // Moves the files from the previous Files folder to the new one.
  struct MoveFiles {
    enum State { kIdle, kRunning, kDone, kFailed };
    std::atomic<int> state{kIdle};
    std::thread worker;
    std::mutex mutex;
    std::string message;  // under mutex
    void Start(const std::filesystem::path& from, const std::filesystem::path& to);
    void Join();
    std::string Message();
  };
  MoveFiles move_files_;
  bool SidebarButton(const char* label, bool selected, float width, float height);
  ImFont* HeadingFont() const;
  bool GameDataValid() const;
  void SetGameData(const std::string& path);
  void SetBind(const std::string& flag, const std::string& keys);
  void SaveSettings();

  rex::ui::ImmediateDrawer* immediate_drawer_;
  rex::ui::Window* window_;
  ImFont* font_;        // the game's MediumFont (text), or null for ImGui's
  ImFont* title_font_;  // the game's TitleFont (titles), or font_
  LauncherSettings settings_;
  std::filesystem::path settings_path_, user_data_root_;
  std::function<void(std::function<void()>)> call_in_ui_thread_deferred_;
  std::function<void()> on_relaunch_;
  std::function<bool(const LauncherSettings&)> in_game_needs_restart_;  // set in game only
  // Opened over the running game (Esc): drawn translucent, the game shows through.
  bool OverGame() const { return bool(in_game_needs_restart_); }
  std::function<void(const LauncherSettings&, bool)> on_resume_;
  // In game: the settings when the launcher opened (Cancel goes back to them).
  LauncherSettings opened_settings_;
  std::string opened_serialized_;
  // live_apply: what on_change_ last applied.
  std::function<void(const LauncherSettings&)> on_change_;
  std::string live_applied_;
  bool resume_requested_ = false;
  bool quit_confirm_ = false;  // the in-game Quit's confirmation is open
  bool restart_confirm_ = false;  // the in-game Restart's confirmation is open
  bool fonts_at_start_ = false;  // the game fonts were there when the launcher opened
  AssetJob asset_job_;
  std::vector<ProfileInfo> profiles_;
  bool saves_scanned_ = false;
  std::vector<EpisodeInfo> episodes_;  // from the game files, in settings_.language
  // Game data > Progress: each episode's chapter-select picture
  // (ChapterArtDir), by stage id; loaded once the asset job has them.
  struct ChapterArt {
    Image picture;
  };
  std::map<int, ChapterArt> chapter_art_;
  bool chapter_art_loaded_ = false;
  uint32_t episodes_language_ = 0;
  std::string confirm_;       // the delete button waiting for a second click
  std::string save_message_;  // result of the last save action
  // Game data > Saves: the slots (save_slots.h), each with its story and
  // achievements, and saves in other places (the default Files folder, next
  // to the launcher), found by ScanSaves.
  struct SlotView {
    SaveSlot slot;
    bool has_progress = false;
    SaveSummary progress;
    std::string modified;  // the save's last write; empty: no save yet
    uint64_t bytes = 0;
    int unlocked = 0;
  };
  std::vector<SlotView> slots_;
  std::string progress_slot_;      // Progress shows this slot's story (id), else the one in use
  std::string achievements_slot_;  // Achievements shows this slot's unlocks (id), else the one in use
  // "2. Saved game (<last saved>)": how a slot is named in the save choosers.
  std::string SlotName(const SlotView& view) const;
  // A save chooser (combo) over the slots (only those with a story if
  // `with_progress`); *chosen is the slot's id, empty for the one in use.
  // True when the choice changed.
  bool SlotCombo(const char* id, std::string* chosen, bool with_progress);
  std::vector<std::filesystem::path> other_saves_;
  // Episodes cleared and counted (the hidden True Episode only once reached).
  std::pair<int, int> StoryCleared(const SaveSummary& progress);
  int saves_tab_shown_ = -1;  // the Game data tab drawn last frame
  bool CanImportSave();
  void ImportSaveFrom(const std::filesystem::path& where);
  Image logo_, panel_, title_, button_;
  Page page_ = Page::kSaves;
  std::vector<GpuInfo> gpus_;
  int automatic_gpu_ = -1;  // what vulkan_device=-1 picks
  // The GPU the game will use (the chosen one, else the automatic one), or null.
  const GpuInfo* PlayGpu() const;
  std::vector<Achievement> achievements_;
  bool achievements_loaded_ = false;
  int achievement_filter_ = 0;  // 0 all, 1 unlocked, 2 locked
  char game_data_buffer_[1024] = {};
  char iso_target_buffer_[1024] = {};
  std::filesystem::path iso_path_;  // dropped / entered disc image waiting to be extracted
  std::string message_;             // shown above Play (validation errors)
  std::string capture_flag_;        // keybind being rebound
  int capture_slot_ = 0;            // 0 = primary key, 1 = alternate
  int keyboard_section_ = 0;        // the pc controls' section shown (input::Section)
  int controls_tab_ = 0;            // 0 test, 1 controller, 2 keyboard, 3 setup, 4 extras
  int controls_tab_request_ = -1;   // a tab to switch to (controller navigation)
  bool pad_test_dialog_ = false;    // Controls > Test's dialog is open
  bool pad_test_on_ = false;        // and has the controller (B held gives it back to the menu)
  // Controller LB / RB: the tabs of the page drawn last (their ids, in order,
  // those the controller steps through) and the one shown; past the first or
  // last, the page before or after, opened on its last or first tab.
  std::vector<int> page_tabs_;
  int page_tab_shown_ = -1;
  Page page_tabs_of_ = Page::kSaves;
  int enter_tab_edge_ = 0;  // a page entered with LT / RT: open its first tab
  bool focus_panel_ = false;  // the cursor goes to the shown page's (tab's) first item
  void FocusPanelHere();
  void NavTab(int id);      // asks the current page's tab bar for tab `id`
  // Controls > Test / Setup read every button: B held this long leaves them.
  std::chrono::steady_clock::time_point nav_back_since_{};
  bool nav_wait_release_ = false;   // no navigation until the controller's buttons are up
  std::unique_ptr<ControllerSetup> setup_;  // while Controls > Setup is shown
  enum { kSettingsSystem, kSettingsDisplay, kSettingsGraphics, kSettingsEnhancements, kSettingsBackup,
         kSettingsAdvanced };
  // Settings > Backup: launcher.cfg, saves, cache, game and add-ons to and
  // from a .zip (backup.h); a lone launcher.cfg as before (this device's
  // folders, GPU and window stay as they are on import).
  void DrawBackup(float scale);
  // Settings > Advanced: environment variables, as rows and as text.
  bool DrawAdvanced(float scale);
  struct EnvRow {
    char name[128] = {};
    char value[1024] = {};
  };
  std::vector<EnvRow> env_rows_;      // the rows shown (settings_.env, plus ones being typed)
  bool env_rows_loaded_ = false;
  char env_text_[8192] = {};          // the paste box
  std::string env_message_;           // after Add from text / Copy
  void ImportSettings(const std::filesystem::path& path);
  std::string backup_message_;
  // What goes in a backup (all by default), and how large each part is now
  // (measured in the background: the game folder takes a moment).
  BackupParts backup_parts_;
  struct BackupMeasure {
    std::atomic<bool> running{false}, ready{false};
    std::thread worker;
    std::mutex mutex;
    BackupSizes sizes;  // under mutex
    void Join();
  };
  BackupMeasure backup_measure_;
  bool backup_measured_ = false;  // started for the sizes shown
  void MeasureBackupParts();
  // A backup zip picked to import: what it has, and what to restore of it.
  std::filesystem::path backup_import_zip_;
  BackupParts backup_import_present_, backup_import_parts_;
  BackupSizes backup_import_sizes_;
  // Writing or restoring a backup in the background.
  struct BackupJob {
    enum State { kIdle, kRunning, kDone, kFailed };
    std::atomic<int> state{kIdle};
    std::thread worker;
    BackupProgress progress;
    std::mutex mutex;
    std::string message;  // under mutex: the error
    bool restoring = false;
    bool handled = false;  // a restore's follow-up (settings, game folder) done
    BackupParts parts;
    std::filesystem::path zip, settings_file, game_dir;
    void Join();
  };
  BackupJob backup_job_;
  void StartBackupExport(std::filesystem::path path);
  void StartBackupRestore();
  void FinishBackupRestore();
  std::filesystem::path BackupGameDir() const;
  enum { kSavesInfo, kSavesProgress, kSavesFolders, kSavesShaders, kSavesDlc };
  int settings_tab_request_ = -1;   // Settings tab to open on the next frame
  int saves_tab_request_ = -1;      // Saves tab to open on the next frame
  int report_tab_request_ = -1;     // Report an issue tab to open on the next frame
  bool link_hovered_ = false;       // About's repository link, last frame
  bool releases_link_hovered_ = false;  // Shaders' releases link, last frame
  double copied_at_ = -10.0;        // About > Copy (ImGui time; -2 = failed)
  std::string copy_error_;          // why it failed
  SDL_Gamepad* pad_ = nullptr;      // opened while Controls is shown
  bool pad_subsystem_ = false;      // SDL_INIT_GAMEPAD held by the launcher
  std::string pad_name_;
  int pad_capture_ = -1;            // controller button being rebound
  uint32_t pad_capture_held_ = 0;   // controls already down when it started
  uint16_t menu_capture_ = 0;       // Menu row: the buttons pressed so far (set when all are up)
  // pad_capture_ for the Menu and Trace rows (past the controls).
  static constexpr int kCaptureMenu = 100, kCaptureTrace = 101;
  ShaderBuild& shader_build_ = SharedShaderBuild();
  size_t shaders_not_in_cache_ = 0;
  bool dlc_shaders_missing_ = false;  // DLC added after the cache was built
  double shaders_checked_at_ = -10.0;
  // Settings > Logs, newest first (read every 2 s while shown).
  struct LogEntry {
    std::filesystem::path path;
    uintmax_t size = 0;
    std::filesystem::file_time_type time;
  };
  std::vector<LogEntry> logs_;
  double logs_checked_at_ = -10.0;
  IsoExtract iso_extract_;
  // The game started by Play.
  struct GameProcess {
    platform::Process process;
    bool stopping = false;  // Stop was pressed
    std::chrono::steady_clock::time_point stop_time{};
    bool Start(std::string* error);
    void Stop();  // SIGTERM, then SIGKILL if it's still there after 5 s
    // Reaps it once it exits: false then (`failed` = it exited with an
    // error, not by Stop).
    bool Poll(bool* failed);
    bool Running() const { return process.Running(); }
    std::filesystem::path log_file;  // the game's log (set by Start; empty if none)
    std::string exit_text;           // how it last exited: "status 0", "signal 11"
  };
  GameProcess game_;
  std::function<void(const LauncherSettings&)> play_here_;  // SetPlayInThisProcess
  std::filesystem::file_time_type settings_saved_time_{};  // after our last save
  bool playing_ = false;
  bool play_without_shaders_ = false;  // Play was pressed once without a shader cache
  bool play_after_build_ = false;  // Play started the shader build: play when it's done
  bool play_at_start_ = false;     // StartDirectly couldn't: press Play on the first frame
  // Debug run (the checkbox under Play): the game started from here gets
  // detailed logs, and when it ends a summary offers a report .zip.
  bool debug_run_ = false;
  struct DebugRun {
    bool active = false;            // the game started as a debug run is running
    bool detailed_before = false;   // Detailed logs as the player had it
    std::chrono::steady_clock::time_point started{};
    std::set<std::string> traces_before;  // trace names already there at Play
    // The summary, once it ended.
    bool summary = false;
    bool failed = false;
    double seconds = 0;
    std::string exit_text;
    std::filesystem::path game_log, launcher_log;
    std::vector<std::filesystem::path> traces;  // taken during the run (.log; .png beside)
    std::vector<char> include;                  // per trace: goes in the report
    std::vector<Image> thumbs;                  // per trace: its picture (Traces tab)
    bool thumbs_loaded = false;
  };
  DebugRun debug_run_state_;
  void StartDebugRun();
  void EndDebugRun(bool failed);
  void DrawDebugRunSummary(float scale);
  // Writes a report .zip in the background (report_job_); Report an issue's
  // Make the report and the debug run's summary.
  void StartReportZip(std::vector<ZipEntry> entries);
  // Frame limiter (the SDK repaints dialogs continuously).
  std::chrono::steady_clock::time_point last_frame_{}, last_input_{};
  void LimitFrameRate(ImGuiIO& io);
};

}  // namespace asura::ui
