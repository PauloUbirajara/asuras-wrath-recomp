// asura_wrath - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <cstdio>
#include <thread>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <system_error>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/system/flags.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/window.h>
#include <imgui.h>
#include <SDL3/SDL_events.h>
#ifdef __ANDROID__
#include <jni.h>
#include <SDL3/SDL_system.h>
#endif
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/xdbf_utils.h>

#include "platform/platform.h"
#include "platform/gpu_driver.h"
#include "platform/stop_thread.h"
#ifdef __ANDROID__
#include <rex/system/interfaces/graphics.h>
#include "platform/android_surface.h"
#endif

#include <rex/input/input_system.h>

#include "debug/compact_log_sink.h"
#include "debug/fault_report.h"
#include "debug/script_input.h"
#include "game/game_check.h"
#include "game/frame_rate.h"
#include "game/scaleform_layout.h"
#include "game/scaleform_pointer.h"
#include "game/game_files.h"
#include "game/skip_intro.h"
#include "game/translation.h"
#include "game/button_prompts.h"
#include "game/package_unpack.h"
#include "game/graphics_effects.h"
#include "input/keyboard_mouse.h"
#include "input/controller_mappings.h"
#include "input/pad_remap.h"
#include "input/menu_gestures.h"
#include "ui/about_info.h"
#include "ui/dlc.h"
#include "ui/game_assets.h"
#include "ui/game_font.h"
#include "ui/fps_counter.h"
#include "ui/game_toast.h"
#include "ui/launcher.h"
#include "ui/launcher_text.h"
#include "ui/beside_launcher.h"
#include "ui/recomp_launcher.h"
#include "ui/discord_presence.h"
#include "game/game_state.h"
#include "ui/notice_toast.h"
#include "ui/window_icon.h"

REXCVAR_DECLARE(bool, launcher);

class AsuraWrathApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;
  ~AsuraWrathApp() override {
    SDL_RemoveEventWatch(&AsuraWrathApp::BackWatch, this);
#ifdef __ANDROID__
    if (android_app_ == this) android_app_ = nullptr;
#endif
  }

#ifdef __ANDROID__
  // InGameMenuActivity closed (GameActivity.nativeMenuClosed, any thread):
  // the game may not get a foreground event under a translucent activity.
  static void NotifyMenuClosed() {
    if (AsuraWrathApp* app = android_app_) {
      app->app_context().CallInUIThreadDeferred([app] { app->OnMenuClosed(); });
    }
  }
#endif

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<AsuraWrathApp>(new AsuraWrathApp(ctx, "asura_wrath_recomp",
        PPCImageConfig));
  }

  // Override virtual hooks for customization:
  // Logs (and the traces in them) go to <Files folder>/logs.
  void OnConfigureLogging(rex::LogConfig& config) override {
    if (const auto files = asura::platform::FilesDir(); !files.empty()) {
      config.log_dir = files / "logs";
    }
    log_dir_ = config.log_dir;
    log_name_prefix_ = config.app_name + "_";
    // Report an issue > Logs > Write log files off: no numbered file (an explicit
    // --log_file still writes one); messages go to the terminal and the
    // in-game console's memory.
    log_files_ = launcher_settings_.log_files || rex::cvar::HasNonDefaultValue("log_file");
    if (!log_files_) {
      config.app_name.clear();
      config.log_to_console = true;
      return;
    }
    // The file through our sink (debug/compact_log_sink.h: repeated debug
    // messages folded): the SDK's own file sink is left out (no app name, the
    // --log_file flag taken here), our sink writes the same file.
    const char* full = std::getenv("ASURA_FULL_LOG");
    if (full && *full == '1') return;
    std::filesystem::path file;
    if (rex::cvar::HasNonDefaultValue("log_file")) {
      file = std::filesystem::absolute(std::string(REXCVAR_GET(log_file)));
      for (auto& entry : rex::cvar::GetRegistry()) {
        if (entry.name == "log_file" && entry.setter) entry.setter("");
      }
    } else {
      // As the SDK numbers them: <app>_NNN.log, one past the highest
      // (<app>_NNN.game.log counts).
      std::error_code ec;
      std::filesystem::create_directories(config.log_dir, ec);
      int highest = 0;
      for (const auto& entry : std::filesystem::directory_iterator(config.log_dir, ec)) {
        if (entry.path().extension() != ".log") continue;
        const std::string stem = entry.path().stem().string();
        if (stem.rfind(log_name_prefix_, 0) != 0) continue;
        const std::string digits = stem.substr(log_name_prefix_.size(),
                                               stem.find('.') == std::string::npos
                                                   ? std::string::npos
                                                   : stem.find('.') - log_name_prefix_.size());
        if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) continue;
        highest = std::max(highest, std::atoi(digits.c_str()));
      }
      file = config.log_dir / fmt::format("{}{:03d}.log", log_name_prefix_, highest + 1);
    }
    config.extra_sinks.push_back(asura::debug::MakeCompactFileSink(file, config.file_pattern));
    config.app_name.clear();
    config.log_file.clear();
    compact_log_file_ = file;
  }
  // This process's log: the given --log_file, else the numbered file the SDK
  // just created (the newest <app>_NNN.log). For Graphics > Logs and the name
  // of the game's log when Play starts it.
  void OnPostInitLogging() override {
    // Again now that the loggers exist (InitLogging rebuilt them) and the
    // config TOML is loaded: sets the gpu category's level.
    asura::ui::ApplyDetailedLogs(launcher_settings_.detailed_logs);
    // Which build this is, first in every log (Settings > About's values).
    {
      const asura::ui::BuildInfo& build = asura::ui::GetBuildInfo();
#if defined(__aarch64__) || defined(_M_ARM64)
      constexpr const char* kArch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
      constexpr const char* kArch = "x86_64";
#else
      constexpr const char* kArch = "unknown";
#endif
#if defined(__ANDROID__)
      constexpr const char* kTarget = "Android";
#elif defined(_WIN32)
      constexpr const char* kTarget = "Windows";
#else
      constexpr const char* kTarget = "Linux";
#endif
      REXLOG_INFO("Asura's Wrath recomp {} ({} {}), commit {} on {} ({}), built {} with {}",
                  build.version, kTarget, kArch, build.commit.empty() ? "?" : build.commit,
                  build.branch.empty() ? "?" : build.branch, build.commit_date, build.build_date,
                  build.compiler);
      std::string system;
      for (const auto& [label, value] : asura::ui::SystemInfo()) {
        system += (system.empty() ? "" : ", ") + label + ": " + value;
      }
      REXLOG_INFO("System: {}", system);
    }
    std::filesystem::path file;
    if (!log_files_) {
      // No file: Play passes none, and the game skips its own as well.
    } else if (!compact_log_file_.empty()) {
      file = compact_log_file_;
    } else if (rex::cvar::HasNonDefaultValue("log_file")) {
      file = std::filesystem::absolute(std::string(REXCVAR_GET(log_file)));
    } else {
      std::error_code ec;
      std::filesystem::file_time_type newest;
      for (const auto& entry : std::filesystem::directory_iterator(log_dir_, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(log_name_prefix_, 0) != 0 || entry.path().extension() != ".log" ||
            name.find(".game.") != std::string::npos) {
          continue;
        }
        const auto time = entry.last_write_time(ec);
        if (file.empty() || time > newest) {
          file = entry.path();
          newest = time;
        }
      }
    }
    asura::ui::SetLogLocation(log_dir_, file);
  }
  void OnPreSetup(rex::RuntimeConfig& config) override {
    // The in-repo mantra renderer, the only one built.
    if (config.gpu_plugin.empty()) {
      config.gpu_plugin = "mantra";
    }
    // The SDK's input drivers, with controller remapping (input/pad_remap.h).
    config.input_factory = [](bool tool_mode) { return asura::input::CreateInputSystem(tool_mode); };

    // Launcher settings (GPU, vsync, fullscreen, keyboard) as defaults for
    // flags nothing else set. VSync defaults on: while any ImGui dialog is up
    // (the launcher, the achievement toast, SDK overlays) the presenter
    // repaints continuously, and with immediate/mailbox that runs uncapped
    // (500-1000 fps), taking GPU time from the game on integrated GPUs. The
    // game itself runs at 30 fps, so vsync costs nothing.
    asura::ui::ApplyLauncherDefaults(launcher_settings_);
    startup_settings_ = launcher_settings_;
    // The language of text the game shows itself (Android has no ImGui
    // launcher to set it): the controller setup hint, the trace note.
    asura::ui::SetLauncherLanguage(launcher_settings_.language);
#ifdef __ANDROID__
    // Settings > GPU driver (Android: a custom one: before the GPU is set up).
    asura::platform::LoadCustomGpuDriver(launcher_settings_.gpu_driver);
    // Audio queued ahead of the output: the SDK's 8 frames (~43 ms) run dry
    // at every phone hitch (a pipeline build, a load) and the gaps crackle;
    // 32 (~170 ms) ride them out.
    if (rex::cvar::GetFlagSource("audio_maxqframes") == rex::cvar::Source::kDefault) {
      rex::cvar::SetFlagByName("audio_maxqframes", "32");
    }
#endif
    // The launcher opens in a window; Play applies the fullscreen setting.
    if (LauncherWanted()) {
      asura::ui::UseWindowForLauncher();
    }

    // First run: the game finds no save and asks "saved data does not exist.
    // Create saved data in selected storage device?" (default button = yes).
    // Answer XAM prompts with their default for this session so the save is
    // created without the dialog. Later sessions show prompts normally.
    if (!SaveDataExists()) {
      REXLOG_INFO("No Asura's Wrath save found; auto-accepting prompts to create it");
      REXCVAR_SET(headless, true);
    }
  }
  // void OnLoadXexImage(std::string& xex_image) override {}
  // void OnPostLoadXexImage() override {}
  void OnPostSetup() override {
    asura::debug::InstallFaultReport(runtime());
    asura::debug::InstallDeviceLostHandler();
#ifdef __ANDROID__
    REXLOG_INFO("audio threads at audio priority: {}", asura::platform::RaiseAudioThreadPriority());
#endif
    // The F3 overlay's FPS (mantra's swap count).
    SetGuestFrameStats(asura::ui::GuestFrameStats);
    // Debug: ASURA_INPUT_SCRIPT drives a scripted gamepad (debug/script_input.h).
    if (auto driver = asura::debug::ScriptInputDriver::FromEnvironment()) {
      if (auto* input = static_cast<rex::input::InputSystem*>(runtime()->input_system())) {
        driver->Setup();
        input->AddDriver(std::move(driver));
      }
    }
  }
  // void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {}

  // bind_achievements (F7): the launcher's Achievements page (over the game in
  // game) instead of the SDK's overlay; F7 again closes it, as Esc. On
  // Android, the app's menu (as Back).
  std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementsOverlay() override {
    if (launcher_ && launcher_->ShowingAchievements()) {
      if (game_running_) launcher_->Back();
    } else if (launcher_) {
      launcher_->ShowAchievements();
    } else {
      ToggleLauncherInGame();
      if (launcher_) launcher_->ShowAchievements();
    }
    return nullptr;  // nothing for the SDK to keep: F7 always comes here
  }

  // Achievement toast in the game's look (ui/game_toast.h): the game's serif
  // bitmap font (from the game data, see ui/game_font.h), optional
  // background/portrait art, the achievement's icon.
  void OnConfigureFonts(ImFontAtlas* atlas) override {
    // The fonts come from the player's game files; extract them once (into
    // the user's cache) when the game folder is known.
    if (!asura::ui::HaveGameFonts()) {
      std::error_code ec;
      const std::filesystem::path game = launcher_settings_.game_data;
      if (!game.empty() && std::filesystem::is_regular_file(game / "default.xex", ec)) {
        std::string error;
        if (!asura::ui::ExtractUiFonts(game, asura::ui::UiCacheDir(), &error)) {
          REXLOG_WARN("Game fonts: {}", error);
        }
      }
    }
    // The achievement list (names, icons) for the launcher's Achievements
    // page, in the game's language: on Android the launcher can't read
    // default.xex itself, so the game writes it (in the background).
    if (asura::ui::CachedAchievementLanguage() != launcher_settings_.language &&
        launcher_settings_.language != 0) {
      std::error_code ec;
      const std::filesystem::path game = launcher_settings_.game_data;
      if (!game.empty() && std::filesystem::is_regular_file(game / "default.xex", ec)) {
        std::thread([game, language = launcher_settings_.language] {
          std::string error;
          if (!asura::ui::ExtractAchievementList(game, asura::ui::AchievementCacheDir(), language,
                                                 &error)) {
            REXLOG_WARN("Achievement list: {}", error);
          }
        }).detach();
      }
    }
    toast_font_ = asura::ui::AddGameFontFamily(atlas, "MediumFont");
    title_font_ = asura::ui::AddGameFontFamily(atlas, "TitleFont");
    // Until the game's fonts are extracted: the bundled Noto Serif (with the
    // launcher's Japanese).
    if (!toast_font_) {
      toast_font_ = asura::ui::AddBundledFont(atlas, false);
      title_font_ = asura::ui::AddBundledFont(atlas, true);
    }
  }
  // The SDK's overlays in the launcher's orange instead of green.
  void OnConfigureStyle(ImGuiStyle& imgui_style, rex::ui::Style& ui_style) override {
    asura::ui::ApplyOrangeAccent(imgui_style, ui_style);
  }
  std::unique_ptr<rex::ui::AchievementNotificationDialog> CreateAchievementNotificationDialog()
      override {
    if (!imgui_drawer() || !immediate_drawer() || !runtime()) {
      return nullptr;
    }
    auto toast = std::make_unique<asura::ui::GameToastDialog>(
        imgui_drawer(), immediate_drawer(), runtime(), toast_font_,
        [context = &app_context()](std::function<void()> function) {
          context->CallInUIThread(std::move(function));
        });
    toast_ = toast.get();
    return toast;
  }
  // Game files swapped for copies (skip the logos, graphics effects): before
  // the game thread starts, which reads its config first thing.
  void OnPreLaunchModule() override {
    UseUnpackedPackages();  // first: the replacements below win over these
    asura::game::ApplyTranslation(runtime(), launcher_settings_.language);
    if (launcher_settings_.skip_intro) asura::game::SkipIntroMovies(runtime());
    // The game's own stick dead zones (0.3 / 0.2) become the launcher's, so
    // a small push moves Asura and the camera (graphics_effects.h).
    asura::game::GraphicsOptions game_options = launcher_settings_.graphics;
    game_options.stick_deadzone[0] = float(std::clamp(launcher_settings_.deadzone_left, 0.0, 0.9));
    game_options.stick_deadzone[1] = float(std::clamp(launcher_settings_.deadzone_right, 0.0, 0.9));
    asura::game::ApplyGraphicsEffects(runtime(), game_options, launcher_settings_.language);
    asura::game::ApplyButtonPrompts(runtime(), launcher_settings_.button_prompts);
    asura::game::StartKeyboardPrompts(runtime(), launcher_settings_.button_prompts);
    asura::game::FixGameToc(runtime());  // after all the replacements
    // Where the player is, for Discord's status (game/game_state.h).
    asura::game::WatchMapLoads(runtime());
    // RecompLauncher shows its own status (recomplauncher.json has no
    // handles_discord_presence): ours would be a second one.
    if (launcher_settings_.discord_status && !asura::ui::FromRecompLauncher()) {
      asura::ui::StartDiscordPresence(runtime()->game_data_root(), launcher_settings_.language);
    }
    UseProfileAchievements();
    StartMemoryLog();
    // Debug runs turn Detailed logs on: the player's game files compared with
    // the copy we test with, for the report (game/game_check.h).
    if (launcher_settings_.detailed_logs) asura::game::StartGameFileCheck(runtime()->game_data_root());
  }
  // The game's packages unpacked once (game/package_unpack.h).
  // ASURA_UNPACK_PACKAGES=1 unpacks what is missing first (blocking).
  void UseUnpackedPackages() {
    const char* env = std::getenv("ASURA_UNPACK_PACKAGES");
    if (!env || *env != '1' || !runtime()) return;
    std::string error;
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency() / 2);
    if (!asura::game::UnpackGamePackages(runtime()->game_data_root(),
                                         asura::game::UnpackedPackagesFolder(), threads, nullptr,
                                         &error) &&
        !error.empty()) {
      REXLOG_WARN("Packages: {}", error);
    }
    asura::game::ApplyUnpackedPackages(runtime());
  }
  // Debug: ASURA_MEMORY_LOG=<seconds> logs the guest's free physical memory
  // (of 512 MB) that often, with the lowest seen.
  void StartMemoryLog() {
    const char* env = std::getenv("ASURA_MEMORY_LOG");
    if (!env || !*env || !runtime() || !runtime()->memory() || memory_log_.joinable()) return;
    const int seconds = std::max(1, std::atoi(env));
    auto* heap = runtime()->memory()->GetPhysicalHeap();
    memory_log_ = asura::StopThread([heap, seconds](asura::StopToken stop) {
      uint64_t lowest = UINT64_MAX;
      int waited = 0;
      while (!stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (++waited < seconds * 10) continue;
        waited = 0;
        const uint64_t free = uint64_t(heap->unreserved_page_count()) * heap->page_size();
        lowest = std::min(lowest, free);
        REXLOG_INFO("Guest physical memory free: {:.1f} MB (lowest {:.1f} MB)",
                    free / 1048576.0, lowest / 1048576.0);
      }
    });
  }
  asura::StopThread memory_log_;
  // Achievement unlocks in the profile's folder, next to its saves
  // (game_assets.h ProfileAchievementFile), as on the console: deleting the
  // profile resets them. The SDK's shared file is moved there the first time.
  void UseProfileAchievements() {
    rex::system::KernelState* kernel = runtime() ? runtime()->kernel_state() : nullptr;
    if (!kernel || !kernel->user_profile()) return;
    const std::filesystem::path files = runtime()->user_data_root();
    if (files.empty()) return;
    const uint32_t title = kernel->title_id();
    const auto file = asura::ui::ProfileAchievementFile(files, kernel->user_profile()->xuid(), title);
    const auto shared = asura::ui::SharedAchievementFile(files, title);
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) && std::filesystem::is_regular_file(shared, ec)) {
      std::filesystem::create_directories(file.parent_path(), ec);
      std::filesystem::rename(shared, file, ec);
      if (ec) {
        REXLOG_WARN("Achievements: can't move {} to {}: {}", shared.string(), file.string(),
                    ec.message());
        return;  // the SDK's file, as before
      }
      REXLOG_INFO("Achievements: moved the unlocks to the profile ({})", file.string());
      std::filesystem::remove(shared.parent_path(), ec);  // only if empty now
    }
    kernel->achievements().SetUnlockSavePath(file);
    kernel->achievements().LoadUnlockState();
    UseLauncherAchievements(kernel, file);
  }
  // The launcher's own record of the unlocks (game_assets.h
  // LauncherAchievementFile): a copy of the SDK's the first time, then every
  // unlock the game asks for, one the SDK already has too (after Reset
  // achievements, the game earns them again here, pop-up included).
  void UseLauncherAchievements(rex::system::KernelState* kernel, const std::filesystem::path& sdk_file) {
    const auto own = asura::ui::LauncherAchievementFile(sdk_file);
    std::error_code ec;
    {
      std::lock_guard<std::mutex> lock(launcher_unlocks_mutex_);
      if (!std::filesystem::is_regular_file(own, ec)) {
        launcher_unlocks_ = asura::ui::ReadUnlocks(sdk_file);
        if (!asura::ui::WriteUnlocks(own, launcher_unlocks_)) {
          REXLOG_WARN("Achievements: can't write {}", own.string());
        }
      } else {
        launcher_unlocks_ = asura::ui::ReadUnlocks(own);
      }
      launcher_unlocks_path_ = own;
    }
    if (launcher_unlocks_handle_) return;
    auto* achievements = &kernel->achievements();
    launcher_unlocks_handle_ = achievements->RegisterRequestCallback(
        [this, achievements](const rex::system::AchievementEvent& event, bool newly_unlocked) {
          const uint32_t id = event.achievement.id;
          {
            std::lock_guard<std::mutex> lock(launcher_unlocks_mutex_);
            if (launcher_unlocks_path_.empty() || launcher_unlocks_.count(id)) return;
            // FILETIME: 100 ns ticks since 1601.
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            launcher_unlocks_[id] = newly_unlocked && event.unlocked_at_filetime
                                        ? event.unlocked_at_filetime
                                        : (uint64_t(now) + 11644473600ull) * 10000000ull;
            if (!asura::ui::WriteUnlocks(launcher_unlocks_path_, launcher_unlocks_)) {
              REXLOG_WARN("Achievements: can't write {}", launcher_unlocks_path_.string());
            }
          }
          REXLOG_INFO("Achievement earned again (launcher record): {:08X}", id);
          // The SDK shows the pop-up for its own new unlocks only.
          if (!newly_unlocked) achievements->ShowAchievementNotification(id);
        });
  }
  std::mutex launcher_unlocks_mutex_;
  std::map<uint32_t, uint64_t> launcher_unlocks_;
  std::filesystem::path launcher_unlocks_path_;
  rex::system::AchievementListenerHandle launcher_unlocks_handle_ = 0;
  void OnPostLaunchModule(rex::system::XThread* thread) override {
    (void)thread;
    asura::game::StartFrameRateHook(runtime());
    asura::game::SetScaleformMemory(runtime()->memory());
    DumpAchievementIcons();
    StartTraceWatcher();
    StartWindowWatcher();
  }
  void OnShutdown() override {
    asura::game::StopFrameRateHook();
    menu_pointer_.reset();
    fps_counter_.reset();
    trace_watcher_ = {};  // stops and joins
    window_watcher_ = {};
    notice_.reset();
  }
  static bool InstallDlcFrom(const std::filesystem::path& files, const std::filesystem::path& from) {
    std::vector<std::filesystem::path> packages, folders, zips;
    asura::ui::FindDlcPackages(from, &packages, &folders, &zips);
    if (packages.empty() && folders.empty() && zips.empty()) {
      std::fprintf(stderr, "DLC: no add-on packages in %s\n", from.string().c_str());
      return false;
    }
    bool ok = true;
    for (const auto& package : packages) {
      std::string error;
      const bool done = asura::ui::InstallDlcPackage(files, package, nullptr, &error);
      std::fprintf(stderr, "DLC: %s: %s\n", package.filename().string().c_str(),
                   done ? "installed" : error.c_str());
      ok &= done;
    }
    for (const auto& folder : folders) {
      std::string error;
      const bool done = asura::ui::InstallDlcFolder(files, folder, nullptr, &error);
      std::fprintf(stderr, "DLC: %s: %s\n", folder.filename().string().c_str(),
                   done ? "installed" : error.c_str());
      ok &= done;
    }
    for (const auto& zip : zips) {
      std::string error;
      int installed = 0;
      const bool done = asura::ui::InstallDlcZip(
          files, zip, nullptr,
          [](const std::string& name) { std::fprintf(stderr, "DLC: unpacking %s\n", name.c_str()); },
          &installed, &error);
      std::fprintf(stderr, "DLC: %s: %d installed%s%s\n", zip.filename().string().c_str(), installed,
                   done ? "" : "; ", done ? "" : error.c_str());
      ok &= done;
    }
    return ok;
  }
  void OnConfigurePaths(rex::PathConfig& paths) override {
    MigrateLegacyFolders(paths);
    // launcher.cfg next to the launcher (it names the Files folder, so it
    // can't live in it).
    launcher_settings_path_ = asura::ui::LauncherSettings::Locate(paths.user_data_root);
#ifndef __ANDROID__  // Android's launcher is LauncherActivity, which checks
    // Only the launcher's starts count (not the game Play starts).
    if (LauncherWanted()) {
      settings_put_back_ = asura::ui::RestoreSettingsIfImportFailed(launcher_settings_path_);
    }
#endif
    std::error_code cfg_ec;
    const bool fresh_install = !std::filesystem::exists(launcher_settings_path_, cfg_ec);
    launcher_settings_.Load(launcher_settings_path_);
#ifndef __ANDROID__
    // A fresh install (no launcher.cfg yet): what the player keeps next to
    // the launcher (the extracted game; a Files folder with saves, ours or
    // Xenia's "content"; add-ons, which the launcher adds). Never once the
    // launcher has settings: the folders chosen there stay.
    asura::ui::SetFreshInstall(fresh_install);
    if (fresh_install) {
      const auto beside = asura::ui::ScanBesideLauncher(asura::platform::LauncherDir());
      bool changed = false;
      if (launcher_settings_.data_folder.empty() && !beside.files.empty() &&
          !asura::ui::HasSaveData(paths.user_data_root) &&
          asura::platform::IsWritable(beside.files)) {
        launcher_settings_.data_folder = beside.files.string();
        changed = true;
      }
      if (launcher_settings_.game_data.empty() && !beside.game.empty() &&
          rex::cvar::GetFlagSource("game_data_root") == rex::cvar::Source::kDefault) {
        launcher_settings_.game_data = beside.game.string();
        changed = true;
      }
      if (changed) launcher_settings_.Save(launcher_settings_path_);
    }
#endif
    // Controls > Setup's mappings, beside it (SDL reads them when its
    // gamepad subsystem starts: the launcher's and the game's).
    asura::input::SetControllerMappingsFile(launcher_settings_path_.parent_path() /
                                            "controller_mappings.txt");
    // The Files folder: saves and profile, caches (platform::CacheDir()),
    // logs. Everything that reads it (here, the mantra plugin, the game Play
    // starts) takes it from the environment. One set in the shell wins.
    if (!std::getenv(asura::platform::kDataDirVariable)) {
      const std::string files = launcher_settings_.data_folder.empty()
                                    ? paths.user_data_root.string()
                                    : launcher_settings_.data_folder;
      asura::platform::SetEnv(asura::platform::kDataDirVariable, files.c_str());
    }
    const std::filesystem::path files = asura::platform::FilesDir();
    paths.user_data_root = files;
    if (rex::cvar::GetFlagSource("cache_root") == rex::cvar::Source::kDefault) {
      paths.cache_root = asura::platform::CacheDir();
    }
    MoveLegacyCache();
    user_data_root_path_ = paths.user_data_root;
    // --prepare (RecompLauncher's setup step, ui/recomp_launcher.h): extracts
    // a --game disc image and builds the shader cache, then exits.
    if (asura::ui::PrepareRequested()) {
      std::exit(asura::ui::RunPrepare());
    }
    // ASURA_INSTALL_DLC=<package file or folder>: installs the add-ons in it
    // (as Game data > DLC does) and exits. For scripts and tests.
    if (const char* dlc = std::getenv("ASURA_INSTALL_DLC"); dlc && *dlc) {
      std::exit(InstallDlcFrom(files, dlc) ? 0 : 1);
    }
    // The config TOML next to the executable if there is one (portable
    // installs), or next to the AppImage / single-file .exe (LauncherDir:
    // the executable runs from a mount or an unpacked copy), else in the
    // Files folder.
    std::error_code ec;
    if (!std::filesystem::exists(paths.config_path, ec)) {
      const auto beside = asura::platform::LauncherDir() / paths.config_path.filename();
      paths.config_path = std::filesystem::exists(beside, ec)
                              ? beside
                              : paths.user_data_root / paths.config_path.filename();
    }
    // Report an issue > Traces: the file that makes mantra trace the next frame
    // (one set in the shell wins). The game Play starts inherits it.
    if (const char* trigger = std::getenv("MANTRA_TRACE_TRIGGER"); !trigger || !*trigger) {
      if (const auto dir = asura::platform::CacheDir(); !dir.empty()) {
        asura::platform::SetEnv("MANTRA_TRACE_TRIGGER", (dir / "trace.now").string().c_str());
      }
    }
    // Each traced frame's file (Report an issue > Traces), not the log.
    if (const auto traces = asura::ui::TraceDirectory(); !traces.empty()) {
      asura::platform::SetEnv("MANTRA_TRACE_DIR", traces.string().c_str());
    }
    // Report an issue > Logs > Detailed logs (off: the default level stays).
    if (launcher_settings_.detailed_logs) asura::ui::ApplyDetailedLogs(true);
    // --game=<folder or .iso> (ui/recomp_launcher.h): as --game_data_root
    // (an image through the copy --prepare extracted).
    if (rex::cvar::GetFlagSource("game_data_root") == rex::cvar::Source::kDefault) {
      if (const auto game = asura::ui::GameArgumentFolder(); !game.empty()) {
        rex::cvar::SetFlagFromCommandLine("game_data_root", game.string());
        paths.game_data_root = game;
      }
    }
    if (rex::cvar::GetFlagSource("game_data_root") == rex::cvar::Source::kDefault) {
      if (launcher_settings_.game_data.empty()) {
        // First start: an "extracted" folder in the working directory or
        // next to the executable (or the AppImage / single-file .exe).
        // (On Android ExePath() stands for the app's own storage folder.)
        for (const auto& dir : {std::filesystem::current_path(ec) / "extracted",
                                rex::filesystem::GetExecutableFolder() / "extracted",
                                asura::platform::ExePath().parent_path() / "extracted",
                                asura::platform::LauncherDir() / "extracted"}) {
          if (std::filesystem::is_regular_file(dir / "default.xex", ec)) {
            launcher_settings_.game_data = dir.string();
            break;
          }
        }
      }
      if (!launcher_settings_.game_data.empty()) {
        paths.game_data_root = launcher_settings_.game_data;
      }
    } else {
      launcher_settings_.game_data = paths.game_data_root.string();
    }
  }

  // The launcher (ui/launcher.h) runs here: the window is up, the game isn't
  // loaded. This process stays the launcher; Play starts the game as another
  // process (this executable with --launcher=false), which takes the path
  // below.
  std::optional<rex::PathConfig> OnFinalizePaths(
      const rex::PathConfig& defaults, std::function<void(rex::PathConfig)> resume) override {
    // The window is up: its icon (assets/ui/icon.png), launcher and game alike.
    asura::ui::ApplyWindowIcon();
    // Esc in game: the launcher over the running game. Registered before the
    // saved keys are applied, so a rebound key sticks.
    // While the keyboard plays and a game bind shares its key (Esc is also
    // Start, the pause menu), a tap is that bind and a hold of 2 s opens it
    // (input/keyboard_mouse.h); in the launcher, Esc goes back.
    rex::ui::RegisterBind("bind_launcher", "Escape", "Open the launcher (in game)", [this] {
      const bool typing = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
      if (game_running_ && !typing && asura::input::TakeLauncherKey(launcher_ != nullptr)) return;
      ToggleLauncherInGame();
    });
    asura::input::SetLauncherOpener([this] {
      app_context().CallInUIThreadDeferred([this] {
        if (!launcher_) ToggleLauncherInGame();
      });
    });
    // Android's Back (and a keyboard's Back key): Esc's job, without being a
    // rebindable key. SDL calls the watch on the thread that queues the event
    // (Android's UI thread), so the work goes to this app's UI thread.
    SDL_AddEventWatch(&AsuraWrathApp::BackWatch, this);
    // Controls > Controller > Menu button: on the input polling thread.
    asura::input::SetMenuButtonHandler([this] {
      app_context().CallInUIThreadDeferred([this] {
        // Not while the launcher listens for the buttons to bind.
        if (launcher_ && launcher_->CapturingPad()) return;
        ToggleLauncherInGame();
      });
    });
#ifdef __ANDROID__
    android_app_ = this;
    // Home, Recents, another app: the swapchain lets go of the surface
    // before Android destroys it, and comes back with the new one.
    surface_lifecycle_ = std::make_unique<asura::platform::AndroidSurfaceLifecycle>(
        app_context(), [this] { return window(); },
        [this]() -> rex::ui::Presenter* {
          auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
          return graphics ? graphics->presenter() : nullptr;
        });
    // Controls › Controller setup (the app's menu, ControllerSetup.kt).
    asura::input::ApplyAndroidControllerSetup(AndroidControllerSetupFile());
#endif
    // F3 in game: trace the next frame (Report an issue > Traces). The SDK's
    // performance overlay, F3 by default, gets no key (ApplyLauncherDefaults).
    rex::ui::RegisterBind("bind_trace", "F3", "Trace the next frame (in game)", [this] {
      // In the game; or in the launcher's window while the game Play
      // started runs (that process traces it).
      if ((game_running_ && !launcher_) || (launcher_ && launcher_->PlayRunning())) {
        asura::ui::RequestTrace();
      }
    });
    // The controller's trace button (Controls > Controller), the same way.
    asura::input::SetTraceButtonHandler([this] {
      app_context().CallInUIThreadDeferred([this] {
        if (launcher_ && launcher_->CapturingPad()) return;
        if ((game_running_ && !launcher_) || (launcher_ && launcher_->PlayRunning())) {
          asura::ui::RequestTrace();
        }
      });
    });
    // Again now that the overlays registered their bind_* keys.
    asura::ui::ApplyLauncherDefaults(launcher_settings_);
    if (!LauncherWanted() || !imgui_drawer()) {
      asura::ui::ApplyWindowSettings(launcher_settings_);
      UpdateFpsCounter();
      game_running_ = true;
      UpdateCursor();
      return defaults;
    }
    launcher_ = std::make_unique<asura::ui::LauncherDialog>(
        imgui_drawer(), immediate_drawer(), window(), toast_font_, title_font_, launcher_settings_,
        launcher_settings_path_, user_data_root_path_,
        [context = &app_context()](std::function<void()> f) {
          context->CallInUIThreadDeferred(std::move(f));
        },
        [] { Restart(/*show_launcher=*/true); });
    if (settings_put_back_) {
      settings_put_back_ = false;
      launcher_->NoteSettingsPutBack();
    }
    // Settings' "Show an example" before the game runs (the SDK makes the
    // game's toast dialog once it starts).
    if (!toast_) {
      launcher_toast_ = std::make_unique<asura::ui::GameToastDialog>(
          imgui_drawer(), immediate_drawer(), nullptr, toast_font_,
          [context = &app_context()](std::function<void()> f) {
            context->CallInUIThreadDeferred(std::move(f));
          });
    }
    if (!asura::platform::CanStartSelf()) {
      // Android: Play starts the game here, as the SDK would have without
      // the launcher (the paths with the game folder chosen in it).
      launcher_->SetPlayInThisProcess(
          [this, defaults, resume = std::move(resume)](const asura::ui::LauncherSettings& s) {
            launcher_.reset();
            launcher_settings_ = s;
            startup_settings_ = s;
            asura::ui::ApplyLauncherDefaults(s);
            asura::ui::ApplyWindowSettings(s);
            asura::ui::ApplyLiveSettings(s);
            rex::PathConfig paths = defaults;
            if (!s.game_data.empty()) paths.game_data_root = s.game_data;
            UpdateFpsCounter();
            game_running_ = true;
            UpdateCursor();
            resume(paths);
          });
    }
    return std::nullopt;
  }

 private:
  // Enhancements > Mouse cursor: auto-hidden in game (the SDK shows it again
  // while the mouse moves).
  void UpdateCursor() {
    // Android: the touch controls step aside while the game menu is open.
    asura::input::SetTouchControlsSuspended(launcher_ != nullptr);
    asura::input::SetPadsToMenu(launcher_ != nullptr && game_running_);
    asura::input::SetLauncherOverGame(launcher_ != nullptr && game_running_);
    if (!window() || !game_running_) return;
    if (!menu_pointer_) {
      menu_pointer_ = std::make_unique<MenuPointer>(window(), [this] { return launcher_ == nullptr; });
    }
    window()->SetCursorVisibility(launcher_settings_.hide_cursor && !launcher_
                                      ? rex::ui::Window::CursorVisibility::kAutoHidden
                                      : rex::ui::Window::CursorVisibility::kVisible);
  }

  // Clicks and taps on the game's menus (game/scaleform_pointer.h), while
  // the launcher isn't open over the game. Android's touches come as the mouse.
  class MenuPointer final : public rex::ui::WindowInputListener {
   public:
    MenuPointer(rex::ui::Window* window, std::function<bool()> active)
        : window_(window), active_(std::move(active)) {
      window_->AddInputListener(this, 0);
    }
    ~MenuPointer() override { window_->RemoveInputListener(this); }
    void OnMouseDown(rex::ui::MouseEvent& e) override {
      if (e.button() != rex::ui::MouseEvent::Button::kLeft || !active_()) return;
      down_ = true;
      Post(asura::game::PointerAction::kDown, asura::input::GestureAction::kDown, e);
    }
    void OnMouseMove(rex::ui::MouseEvent& e) override {
      if (active_()) Post(asura::game::PointerAction::kMove, asura::input::GestureAction::kMove, e);
    }
    void OnMouseUp(rex::ui::MouseEvent& e) override {
      if (e.button() != rex::ui::MouseEvent::Button::kLeft || !down_) return;
      down_ = false;
      Post(asura::game::PointerAction::kUp, asura::input::GestureAction::kUp, e);
    }

   private:
    void Post(asura::game::PointerAction action, asura::input::GestureAction gesture,
              const rex::ui::MouseEvent& e) {
      const int width = int(window_->GetActualPhysicalWidth());
      const int height = int(window_->GetActualPhysicalHeight());
      asura::game::PostMenuPointer(action, e.x(), e.y(), width, height);
      asura::input::MenuGesture(gesture, float(e.x()), float(e.y()), width, height);
    }
    rex::ui::Window* window_;
    std::function<bool()> active_;
    bool down_ = false;
  };
  std::unique_ptr<MenuPointer> menu_pointer_;

  // Enhancements > Sound: mute while the window isn't focused (audio_mute is
  // read per audio buffer), unless the config file or command line set it.
  void OnWindowFocusChanged(bool focused) override {
    const auto source = rex::cvar::GetFlagSource("audio_mute");
    const bool ours = source == rex::cvar::Source::kDefault || source == rex::cvar::Source::kRuntime;
    if (!ours) return;
    const bool mute = !focused && launcher_settings_.mute_background && game_running_;
    if (mute != muted_in_background_) {
      muted_in_background_ = mute;
      rex::cvar::SetFlagByName("audio_mute", mute ? "true" : "false");
    }
  }

  // Graphics > "Show the frame rate".
  void UpdateFpsCounter() {
    if (launcher_settings_.show_fps && !fps_counter_ && imgui_drawer()) {
      fps_counter_ = std::make_unique<asura::ui::FpsCounterDialog>(imgui_drawer(), toast_font_);
    } else if (!launcher_settings_.show_fps) {
      fps_counter_.reset();
    }
  }

  static bool SDLCALL BackWatch(void* self, SDL_Event* e) {
    auto* app = static_cast<AsuraWrathApp*>(self);
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_AC_BACK &&
        !e->key.repeat) {
      app->app_context().CallInUIThreadDeferred([app] { app->OnBack(); });
    }
#ifdef __ANDROID__
    // Back from the Android menu (GameActivity.openMenu): its changes.
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
      app->app_context().CallInUIThreadDeferred([app] { app->OnMenuClosed(); });
    }
#endif
    return true;
  }

  // Back: the launcher's own Back (drawer, confirmations, resume), or, in
  // game, opens the launcher (on Android, the app's own menu: the Kotlin
  // launcher over the paused game).
  void OnBack() {
    if (launcher_) {
      launcher_->Back();
    } else {
      ToggleLauncherInGame();
    }
  }

#ifdef __ANDROID__
  // GameActivity.openMenu() (InGameMenuActivity, the launcher's pages with
  // Resume, Restart and Quit). False if the activity has no such method.
  bool OpenAndroidMenu() {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return false;
    jclass cls = env->GetObjectClass(activity);
    jmethodID open = env->GetMethodID(cls, "openMenu", "()V");
    if (open) {
      env->CallVoidMethod(activity, open);
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      open = nullptr;
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return open != nullptr;
  }

  // The game is back in front: the menu may have changed launcher.cfg (the
  // live settings apply now; the others at the next start, as the menu said)
  // or the controller setup, or asked for an example toast (a note next to
  // launcher.cfg).
  void OnMenuClosed() {
    std::error_code ec;
    const auto dir = launcher_settings_path_.parent_path();
    // The note is for this close only: one left over (the game wasn't
    // running) must not show on a later one.
    const bool toast_example = std::filesystem::remove(dir / ".toast_example", ec);
    if (!game_running_) return;
    asura::ui::LauncherSettings s;
    if (s.Load(launcher_settings_path_)) {
      launcher_settings_ = s;
      asura::ui::ApplyLiveSettings(s);
      asura::ui::SetLauncherLanguage(s.language);
      UpdateFpsCounter();
    }
    asura::input::ApplyAndroidControllerSetup(AndroidControllerSetupFile());
    // Settings' "Show an example": the first achievement, as a toast.
    if (toast_example) {
      rex::system::AchievementEvent sample;
      const auto list = achievements().ListAchievements();
      if (!list.empty()) {
        sample.achievement = list.front();
      } else {
        sample.achievement.label = "Achievement";
        sample.achievement.gamerscore = 20;
      }
      asura::ui::PreviewToast(sample);
    }
  }
#endif

#ifdef __ANDROID__
  std::filesystem::path AndroidControllerSetupFile() const {
    return launcher_settings_path_.parent_path() / "controller_setup_android.txt";
  }
#endif

  // bind_launcher (Esc): opens the launcher over the game, or resumes from it.
  // The game keeps running underneath.
  // On Android every way in (Back, Esc, a pad's bind) opens the app's own
  // menu (InGameMenuActivity) instead: this one isn't used there.
  void ToggleLauncherInGame() {
    if (!game_running_ || !imgui_drawer()) return;
    // Esc also closes the SDK's console and settings overlays.
    if (ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput) return;
    if (launcher_) {
      launcher_->Back();
      return;
    }
#ifdef __ANDROID__
    if (!OpenAndroidMenu()) REXLOG_WARN("GameActivity.openMenu failed");
    return;
#endif
    if (window()) window()->SetCursorVisibility(rex::ui::Window::CursorVisibility::kVisible);
    asura::input::SetTouchControlsSuspended(true);
    asura::input::SetPadsToMenu(true);
    asura::input::SetLauncherOverGame(game_running_);
    launcher_ = std::make_unique<asura::ui::LauncherDialog>(
        imgui_drawer(), immediate_drawer(), window(), toast_font_, title_font_, launcher_settings_,
        launcher_settings_path_, user_data_root_path_,
        [context = &app_context()](std::function<void()> f) {
          context->CallInUIThreadDeferred(std::move(f));
        },
        [] { Restart(/*show_launcher=*/true); });
    // The game folder and language the game runs with (the settings may ask
    // for others, from the next start): from before any in-game change.
    if (!running_captured_) {
      running_game_data_ = launcher_settings_.game_data;
      running_language_ = launcher_settings_.language;
      running_captured_ = true;
    }
    launcher_->SetInGame(
        [this](const asura::ui::LauncherSettings& s) {
          // Fixed once the game runs: the presenter's (NeedsRestart), the
          // game folder and the game's language.
          return asura::ui::NeedsRestart(startup_settings_, s) ||
                 s.game_data != running_game_data_ || s.language != running_language_;
        },
        [this](const asura::ui::LauncherSettings& s, bool restart) {
          launcher_.reset();
          if (restart) Restart(/*show_launcher=*/false);
          // Settings the presenter or the game fixed at start keep their
          // running values until the next start; the saved (and next
          // opened) settings are the chosen ones, so reopening the launcher
          // doesn't undo them.
          launcher_settings_ = s;
          asura::ui::ApplyWindowSettings(s);
          asura::ui::ApplyLiveSettings(s);
          UpdateFpsCounter();
          UpdateCursor();
        },
        // live_apply: the same, with the launcher still open.
        [this](const asura::ui::LauncherSettings& s) {
          launcher_settings_ = s;
          asura::ui::ApplyWindowSettings(s);
          asura::ui::ApplyLiveSettings(s);
          UpdateFpsCounter();
        });
  }

  static bool LauncherWanted() {
    return REXCVAR_GET(launcher) && !std::getenv("ASURA_INPUT_SCRIPT");
  }

  // Runs this executable again with the same arguments, skipping the
  // launcher unless `show_launcher`. Only returns if exec fails.
  static void Restart(bool show_launcher) {
    std::vector<std::string> args = asura::platform::ExeArgs();
    if (args.empty()) return;
    if (!show_launcher) args.push_back("--launcher=false");
    REXLOG_INFO("Restarting ({})", show_launcher ? "launcher" : "graphics settings");
    rex::FlushLogging();
    asura::platform::ReplaceProcess(asura::platform::ExePath(), args);
    REXLOG_ERROR("Restart failed; graphics settings apply on the next start");
  }

  // Builds before the rename used the folder name "asura_wrath" (user data
  // under ~/.local/share, caches under ~/.cache). Move them to the
  // "asura_wrath_recomp" names once, so saves and the shader cache survive.
  static void MigrateLegacyFolders(const rex::PathConfig& paths) {
    auto move_once = [](const std::filesystem::path& to) {
      if (to.empty() || to.filename() != "asura_wrath_recomp") return;
      const std::filesystem::path from = to.parent_path() / "asura_wrath";
      std::error_code ec;
      if (std::filesystem::exists(to, ec) || !std::filesystem::is_directory(from, ec)) return;
      std::filesystem::rename(from, to, ec);
      if (ec) {
        REXLOG_WARN("Could not move {} to {}: {}", from.string(), to.string(), ec.message());
      } else {
        REXLOG_INFO("Moved {} to {}", from.string(), to.string());
      }
    };
    move_once(paths.user_data_root);
    move_once(asura::platform::LegacyCacheDir());
  }

  // Builds before the single Files folder kept the caches in ~/.cache. Move
  // them into <Files folder>/cache once (unless it has its own already).
  static void MoveLegacyCache() {
    namespace fs = std::filesystem;
    const fs::path from = asura::platform::LegacyCacheDir(), to = asura::platform::CacheDir();
    std::error_code ec;
    if (from.empty() || to.empty() || fs::exists(to, ec) || !fs::is_directory(from, ec)) return;
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    if (ec) {  // another drive: copy, then remove the original
      ec.clear();
      fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
      if (!ec) fs::remove_all(from, ec);
    }
    if (ec) {
      REXLOG_WARN("Could not move {} to {}: {}", from.string(), to.string(), ec.message());
    } else {
      REXLOG_INFO("Moved {} to {}", from.string(), to.string());
    }
  }

  // Debug: ASURA_DUMP_ACHIEVEMENTS=<dir> writes the title's achievement icons
  // (XDBF images, PNG) as <id>.png, the title icon as title.png, and an
  // achievements.tsv (id, image, gamerscore, name, description).
  void DumpAchievementIcons() {
    const char* dir = std::getenv("ASURA_DUMP_ACHIEVEMENTS");
    if (!dir || !*dir || !runtime() || !runtime()->kernel_state()) return;
    const auto db = runtime()->kernel_state()->title_xdbf();
    if (!db.is_valid()) return;
    const std::filesystem::path out(dir);
    std::error_code ec;
    std::filesystem::create_directories(out, ec);
    auto write_image = [&](uint64_t image_id, const std::string& name) {
      const auto block = db.GetEntry(rex::system::util::XdbfSection::kImage, image_id);
      if (!block) return;
      std::ofstream(out / name, std::ios::binary)
          .write(reinterpret_cast<const char*>(block.buffer), std::streamsize(block.size));
    };
    write_image(0x8000, "title.png");
    std::ofstream tsv(out / "achievements.tsv");
    tsv << "id\timage\tgamerscore\tname\tdescription\n";
    for (const auto& a : achievements().ListAchievements()) {
      write_image(a.image_id, std::to_string(a.id) + ".png");
      tsv << a.id << '\t' << a.image_id << '\t' << a.gamerscore << '\t' << a.label << '\t'
          << a.description << '\n';
    }
    REXLOG_INFO("Dumped achievement icons to {}", out.string());
  }

  ImFont* toast_font_ = nullptr;  // MediumFont, also the launcher's text
  ImFont* title_font_ = nullptr;  // TitleFont, the launcher's titles
  asura::ui::GameToastDialog* toast_ = nullptr;  // owned by the SDK
  std::unique_ptr<asura::ui::GameToastDialog> launcher_toast_;  // examples before the game runs

  // The window's size, as it changes (fullscreen, resizes, monitors), for how
  // mantra shows the frame (stretched, movies' own bars).
  void StartWindowWatcher() {
    if (window_watcher_.joinable()) return;
    if (!window()) {
      REXLOG_WARN("Window watcher: no window yet; widescreen and movie placement won't follow it");
      return;
    }
    window_watcher_ = asura::StopThread([this](asura::StopToken stop) {
      while (!stop.stop_requested()) {
        if (rex::ui::Window* w = window()) {
          const uint32_t width = w->GetActualPhysicalWidth(), height = w->GetActualPhysicalHeight();
          if (width && height) asura::ui::SetGameWindowSize(width, height);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
      }
    });
  }
  asura::StopThread window_watcher_;

  // "Frame N traced" at the top of the screen when mantra finishes a trace
  // (F3 or Report an issue > Traces): <trigger>.done is rewritten with its number.
  void StartTraceWatcher() {
    const std::filesystem::path done = asura::ui::TraceDoneFile();
    if (done.empty() || !imgui_drawer() || trace_watcher_.joinable()) return;
    asura::ui::SetLauncherLanguage(launcher_settings_.language);
    trace_watcher_ = asura::StopThread([this, done](asura::StopToken stop) {
      // By the frame number in the file, not its time: on filesystems with
      // coarse timestamps two traces within a second kept the same time and
      // the second showed nothing.
      auto read_frame = [&done] {
        unsigned long long frame = 0;
        if (std::ifstream in(done); in) in >> frame;
        return frame;
      };
      // (The time still counts: the same frame number can come again in a
      // later session.)
      std::error_code ec;
      unsigned long long last = read_frame();
      auto last_time = std::filesystem::last_write_time(done, ec);
      while (!stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const auto time = std::filesystem::last_write_time(done, ec);
        if (ec) continue;
        const unsigned long long frame = read_frame();
        if (!frame || (frame == last && time == last_time)) continue;
        last = frame;
        last_time = time;
        // Settings > Frame traces > Show a notice.
        if (!asura::ui::GetTraceOptions().notice) continue;
        char text[96];
        std::snprintf(text, sizeof(text), asura::ui::T("Frame %llu traced"), frame);
        app_context().CallInUIThread([this, line = std::string(text)] {
          if (!notice_) {
            notice_ = std::make_unique<asura::ui::NoticeDialog>(
                imgui_drawer(), toast_font_, [context = &app_context()](std::function<void()> f) {
                  context->CallInUIThread(std::move(f));
                });
          }
          notice_->Show(line);
        });
      }
    });
  }
  std::unique_ptr<asura::ui::NoticeDialog> notice_;
  asura::StopThread trace_watcher_;

  // Saves live at <user_data>/<profile xuid>/43430817/00000001/SAVEDATA.DAT
  // (title id 43430817, content type 1 = saved game). Any profile counts.
  bool SaveDataExists() const {
    std::error_code ec;
    if (user_data_root_path_.empty() ||
        !std::filesystem::is_directory(user_data_root_path_, ec)) {
      return false;
    }
    for (const auto& profile : std::filesystem::directory_iterator(user_data_root_path_, ec)) {
      if (std::filesystem::exists(
              profile.path() / "43430817" / "00000001" / "SAVEDATA.DAT", ec)) {
        return true;
      }
    }
    return false;
  }

  std::filesystem::path user_data_root_path_;
  asura::ui::LauncherSettings launcher_settings_, startup_settings_;
  bool running_captured_ = false;
  std::string running_game_data_;
  uint32_t running_language_ = 0;
  bool settings_put_back_ = false;  // RestoreSettingsIfImportFailed at start
  bool game_running_ = false;
  bool muted_in_background_ = false;  // audio_mute set by OnWindowFocusChanged  // past the launcher (bind_launcher works from then on)
  std::filesystem::path launcher_settings_path_;
  std::filesystem::path log_dir_;
  std::string log_name_prefix_;
  std::filesystem::path compact_log_file_;  // the log file, written by our sink
  bool log_files_ = true;  // Report an issue > Logs > Write log files (or an explicit --log_file)
  std::unique_ptr<asura::ui::LauncherDialog> launcher_;
  std::unique_ptr<asura::ui::FpsCounterDialog> fps_counter_;
#ifdef __ANDROID__
  static inline AsuraWrathApp* android_app_ = nullptr;
  std::unique_ptr<asura::platform::AndroidSurfaceLifecycle> surface_lifecycle_;
#endif
};

#ifdef __ANDROID__
extern "C" JNIEXPORT void JNICALL
Java_org_asurawrath_recompiled_GameActivity_nativeMenuClosed(JNIEnv*, jclass) {
  AsuraWrathApp::NotifyMenuClosed();
}

// The launcher's process (GameProgress.extractPictures): the episodes'
// round pictures (and the add-ons' in <files>), into the app's own cache
// (`out_dir`), so Progress has them before the game ever starts. Null: up
// to date; "": written; else why none could be.
extern "C" JNIEXPORT jstring JNICALL
Java_org_asurawrath_recompiled_GameProgress_nativeExtractPictures(JNIEnv* env, jclass,
                                                                    jstring game_dir,
                                                                    jstring files_dir,
                                                                    jstring out_dir) {
  auto text = [env](jstring s) {
    const char* chars = env->GetStringUTFChars(s, nullptr);
    std::string out = chars ? chars : "";
    if (chars) env->ReleaseStringUTFChars(s, chars);
    return out;
  };
  const std::filesystem::path game = text(game_dir);
  const std::filesystem::path files = text(files_dir);
  const std::filesystem::path out = text(out_dir);
  const std::filesystem::path dlc = asura::ui::DlcFolder(files);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(game / "default.xex", ec)) {
    return env->NewStringUTF("no default.xex in the game folder");
  }
  if (asura::ui::ChapterArtWanted(game, dlc, out).empty()) return nullptr;
  std::string error;
  if (!asura::ui::ExtractChapterArt(game, dlc, out, &error)) {
    return env->NewStringUTF(error.empty() ? "no pictures found" : error.c_str());
  }
  return env->NewStringUTF("");
}
#endif
