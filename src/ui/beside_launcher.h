// What a player keeps next to the launcher (the program, the AppImage or the
// single-file .exe: platform::LauncherDir()): the extracted game, a Files
// folder with saves (this game's or Xenia's "content" folder, same layout),
// add-on packages or their zips. Found on start, so a folder set up like
// that works without picking anything in Game data > Folders.
#pragma once

#include <filesystem>
#include <vector>

namespace asura::ui {

struct BesideLauncher {
  std::filesystem::path game;   // a folder with default.xex
  std::filesystem::path files;  // a folder with <profile>/43430817/00000001/SAVEDATA.DAT
};

// Looks in `dir` and its folders, `depth` levels down.
BesideLauncher ScanBesideLauncher(const std::filesystem::path& dir, int depth = 3);

// No launcher.cfg at start: only then is anything taken from next to the
// launcher (set by the app, read by the launcher for the add-ons).
void SetFreshInstall(bool fresh);
bool FreshInstall();

// A save of this game in a Files folder (any profile).
bool HasSaveData(const std::filesystem::path& files);

}  // namespace asura::ui
