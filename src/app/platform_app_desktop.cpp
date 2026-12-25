// The desktop app (Windows, Linux): its own ImGui launcher, started next to
// the files the player keeps (src/app/platform_app.h).

#include "app/platform_app.h"

#include "generated/default/asurawrath_pch.h"

#include "asura_wrath_app.h"

namespace asura::app {

class DesktopApp final : public PlatformApp {
 public:
  explicit DesktopApp(AsuraWrathApp& app) : app_(app) {}

  void BeforeSettingsLoad() override {
    // Only the launcher's starts count (not the game Play starts).
    if (app_.LauncherWanted()) {
      app_.settings_put_back_ = asura::ui::RestoreSettingsIfImportFailed(app_.launcher_settings_path_);
    }
  }

  void AfterSettingsLoad(bool fresh_install, const std::filesystem::path& user_data_root) override {
    // A fresh install (no launcher.cfg yet): what the player keeps next to
    // the launcher (the extracted game; a Files folder with saves, ours or
    // Xenia's "content"; add-ons, which the launcher adds). Never once the
    // launcher has settings: the folders chosen there stay.
    asura::ui::SetFreshInstall(fresh_install);
    if (!fresh_install) return;
    auto& settings = app_.launcher_settings_;
    const auto beside = asura::ui::ScanBesideLauncher(asura::platform::LauncherDir());
    bool changed = false;
    if (settings.data_folder.empty() && !beside.files.empty() &&
        !asura::ui::HasSaveData(user_data_root) && asura::platform::IsWritable(beside.files)) {
      settings.data_folder = beside.files.string();
      changed = true;
    }
    if (settings.game_data.empty() && !beside.game.empty() &&
        rex::cvar::GetFlagSource("game_data_root") == rex::cvar::Source::kDefault) {
      settings.game_data = beside.game.string();
      changed = true;
    }
    if (changed) settings.Save(app_.launcher_settings_path_);
  }

 private:
  AsuraWrathApp& app_;
};

std::unique_ptr<PlatformApp> PlatformApp::Create(AsuraWrathApp& app) {
  return std::make_unique<DesktopApp>(app);
}

}  // namespace asura::app
