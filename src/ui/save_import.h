// Game data > Saves: bring in a save from elsewhere (another computer, an
// older version's folder, Xenia's content folder). Android does the same in
// LauncherActivity (importSave).
#pragma once

#include <filesystem>
#include <string>

namespace asura::ui {

// The save file (SAVEDATA.DAT) in what the player picked or dropped: the file
// itself, or any folder holding one a few levels down (a Files folder,
// Xenia's "content" folder, a profile folder...). The newest if several.
// Empty if none reads as a save of this game.
std::filesystem::path FindSaveFile(const std::filesystem::path& where);

// Where the game keeps its save in the Files folder `files` (the SDK's one
// profile, B13EBABEBABEBABE, as Xenia's).
std::filesystem::path SaveFileIn(const std::filesystem::path& files);

// Copies `from` in as the save of `files`. The save there, if any, is moved
// to files/save_backups/<date time>/ first (*backup is that folder). Empty on
// success, else what went wrong.
std::string ImportSave(const std::filesystem::path& from, const std::filesystem::path& files,
                       std::filesystem::path* backup);

}  // namespace asura::ui
