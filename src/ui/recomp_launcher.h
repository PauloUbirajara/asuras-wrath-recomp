#pragma once
// RecompLauncher support (https://github.com/elripalda/RecompLauncher; the
// manifest is recomplauncher.json at the top of the repository, shipped next to
// the executable by tools/package.sh).
//
//   --game=<path>  the player's copy: the extracted folder (with default.xex)
//                  or the disc image (.iso). An image is used through the
//                  copy --prepare extracted (<Files>/cache/game_files).
//   --prepare      headless setup (RecompLauncher's "prepare" step): extracts
//                  an image, then builds the shader cache, printing
//                  "progress <0-1> <text>" lines; "wrong-input game <reason>"
//                  for a copy that can't be used. Exits 0 when ready.
//
// Anyone may use them; RecompLauncher also sets RECOMPLAUNCHER=1 and points
// the Files folder at its data folder (ASURA_DATA_DIR={data}).
#include <filesystem>

namespace asura::ui {

// Started by RecompLauncher (RECOMPLAUNCHER=1).
bool FromRecompLauncher();

// --game, as a game folder: the folder itself, or an image's extracted copy
// when it is complete. Empty without --game, or when it isn't usable (yet).
std::filesystem::path GameArgumentFolder();

// --prepare was given.
bool PrepareRequested();
// The setup step; returns the exit code. Needs the Files folder set
// (ASURA_DATA_DIR).
int RunPrepare();

}  // namespace asura::ui
