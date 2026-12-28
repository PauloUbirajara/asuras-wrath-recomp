// The Android app: the Kotlin launcher (LauncherActivity) starts the game,
// and in game the app's own menu (InGameMenuActivity) stands in for the ImGui
// launcher (src/app/platform_app.h). The import guard and the fresh-install
// scan are LauncherActivity's.

#include "app/platform_app.h"

#include <atomic>

#include <jni.h>
#include <SDL3/SDL_system.h>

#include "generated/default/asurawrath_pch.h"

#include <rex/system/interfaces/graphics.h>

#include "asura_wrath_app.h"
#include "platform/android_surface.h"

namespace asura::app {

class AndroidApp final : public PlatformApp {
 public:
  explicit AndroidApp(AsuraWrathApp& app) : app_(app) {}
  ~AndroidApp() override {
    AndroidApp* self = this;
    current_.compare_exchange_strong(self, nullptr);
  }

  void BeforeRuntimeSetup() override {
    // Settings > GPU driver (a custom one: before the GPU is set up).
    asura::platform::LoadCustomGpuDriver(app_.launcher_settings_.gpu_driver);
    // Audio queued ahead of the output: the SDK's 8 frames (~43 ms) run dry
    // at every phone hitch (a pipeline build, a load) and the gaps crackle;
    // 32 (~170 ms) ride them out.
    if (rex::cvar::GetFlagSource("audio_maxqframes") == rex::cvar::Source::kDefault) {
      rex::cvar::SetFlagByName("audio_maxqframes", "32");
    }
  }

  void AfterRuntimeSetup() override {
    REXLOG_INFO("audio threads at audio priority: {}", asura::platform::RaiseAudioThreadPriority());
  }

  void OnWindowReady() override {
    current_ = this;
    // Home, Recents, another app: the swapchain lets go of the surface
    // before Android destroys it, and comes back with the new one.
    surface_lifecycle_ = std::make_unique<asura::platform::AndroidSurfaceLifecycle>(
        app_.app_context(), [this] { return app_.window(); },
        [this]() -> rex::ui::Presenter* {
          auto* graphics = app_.runtime() ? app_.runtime()->graphics_system() : nullptr;
          return graphics ? graphics->presenter() : nullptr;
        });
    // Controls › Controller setup (the app's menu, ControllerSetup.kt).
    asura::input::ApplyAndroidControllerSetup(ControllerSetupFile());
  }

  void OnSdlEvent(const SDL_Event& event) override {
    // Enhancements' pause_background: the game waits while the app is in
    // the background (Home, Recents, another app; the menu has its own).
    // An event watch: on SDL's UI thread, before it parks.
    if (event.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
      asura::game::SetGamePaused(asura::game::PauseReason::kBackground, app_.BackgroundPauseWanted());
    }
    // Back from the Android menu (GameActivity.openMenu): its changes.
    if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
      asura::game::SetGamePaused(asura::game::PauseReason::kBackground, false);
      MenuClosedSoon();
    }
  }

  // GameActivity.openMenu() (InGameMenuActivity, the launcher's pages with
  // Resume, Restart and Quit). False if the activity has no such method.
  bool OpenInGameMenu() override {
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
    if (!open) REXLOG_WARN("GameActivity.openMenu failed");
    // The game waits under the menu until it closes (OnMenuClosed).
    if (open && app_.game_running_) asura::game::SetGamePaused(asura::game::PauseReason::kMenu, true);
    return true;  // never the ImGui launcher here
  }

  // InGameMenuActivity closed (GameActivity.nativeMenuClosed, any thread):
  // the game may not get a foreground event under a translucent activity.
  static void NotifyMenuClosed() {
    if (AndroidApp* app = current_.load()) app->MenuClosedSoon();
  }

 private:
  void MenuClosedSoon() {
    app_.app_context().CallInUIThreadDeferred([this] { OnMenuClosed(); });
  }

  std::filesystem::path ControllerSetupFile() const {
    return app_.launcher_settings_path_.parent_path() / "controller_setup_android.txt";
  }

  // The game is back in front: the menu may have changed launcher.cfg (the
  // live settings apply now; the others at the next start, as the menu said)
  // or the controller setup, or asked for an example toast (a note next to
  // launcher.cfg).
  void OnMenuClosed() {
    std::error_code ec;
    const auto dir = app_.launcher_settings_path_.parent_path();
    // The note is for this close only: one left over (the game wasn't
    // running) must not show on a later one.
    const bool toast_example = std::filesystem::remove(dir / ".toast_example", ec);
    asura::game::SetGamePaused(asura::game::PauseReason::kMenu, false);
    if (!app_.game_running_) return;
    asura::ui::LauncherSettings s;
    if (s.Load(app_.launcher_settings_path_)) {
      app_.launcher_settings_ = s;
      asura::ui::ApplyLiveSettings(s);
      asura::ui::SetLauncherLanguage(s.language);
      app_.UpdateFpsCounter();
    }
    asura::input::ApplyAndroidControllerSetup(ControllerSetupFile());
    // Settings' "Show an example": the first achievement, as a toast.
    if (toast_example) {
      rex::system::AchievementEvent sample;
      const auto list = app_.achievements().ListAchievements();
      if (!list.empty()) {
        sample.achievement = list.front();
      } else {
        sample.achievement.label = "Achievement";
        sample.achievement.gamerscore = 20;
      }
      asura::ui::PreviewToast(sample);
    }
  }

  AsuraWrathApp& app_;
  std::unique_ptr<asura::platform::AndroidSurfaceLifecycle> surface_lifecycle_;
  static inline std::atomic<AndroidApp*> current_{nullptr};
};

std::unique_ptr<PlatformApp> PlatformApp::Create(AsuraWrathApp& app) {
  return std::make_unique<AndroidApp>(app);
}

}  // namespace asura::app

extern "C" JNIEXPORT void JNICALL
Java_org_asurawrath_recompiled_GameActivity_nativeMenuClosed(JNIEnv*, jclass) {
  asura::app::AndroidApp::NotifyMenuClosed();
}

// The launcher's process (GameProgress.extractPictures): the episodes'
// round pictures (and the add-ons' in <files>), into the app's own cache
// (`out_dir`), so Progress has them before the game ever starts. Null: up
// to date; "": written; else why none could be.
extern "C" JNIEXPORT jstring JNICALL
Java_org_asurawrath_recompiled_game_GameProgress_nativeExtractPictures(JNIEnv* env, jclass,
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
