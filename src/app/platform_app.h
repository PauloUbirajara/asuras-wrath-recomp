#pragma once

// What the desktop and Android builds of the app do differently, at the
// points of its start and run where they differ. One implementation is built
// per target (CMakeLists.txt: platform_app_desktop.cpp or
// platform_app_android.cpp), so asura_wrath_app.h has no platform branches.

#include <filesystem>
#include <memory>

class AsuraWrathApp;
union SDL_Event;

namespace asura::app {

class DesktopApp;
class AndroidApp;

class PlatformApp {
 public:
  virtual ~PlatformApp() = default;
  static std::unique_ptr<PlatformApp> Create(AsuraWrathApp& app);

  // launcher.cfg located, not loaded yet (desktop: puts back the settings a
  // failed import left).
  virtual void BeforeSettingsLoad() {}
  // launcher.cfg loaded; `fresh_install`: there was none (desktop: looks
  // beside the launcher for the game, saves and add-ons).
  virtual void AfterSettingsLoad(bool fresh_install, const std::filesystem::path& user_data_root) {
    (void)fresh_install;
    (void)user_data_root;
  }
  // OnPreSetup, after the settings are applied, before the GPU is set up.
  virtual void BeforeRuntimeSetup() {}
  // OnPostSetup: the runtime is up.
  virtual void AfterRuntimeSetup() {}
  // The window and its binds are set up.
  virtual void OnWindowReady() {}
  // An SDL event, on the thread that queues it (SDL_AddEventWatch).
  virtual void OnSdlEvent(const SDL_Event& event) { (void)event; }
  // Opens the platform's own in-game menu; false: it has none (the
  // launcher opens over the game).
  virtual bool OpenInGameMenu() { return false; }
};

}  // namespace asura::app
