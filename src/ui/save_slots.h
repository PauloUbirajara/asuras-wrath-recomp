// Game data > Saves: a list of saves (slots), one of them in use. A save
// added from elsewhere (another computer, an older version's folder, Xenia)
// gets its own slot and is put in use; the others wait in the Files folder
// and can be switched back to, each with its own progress and achievements.
// Android does the same in LauncherActivity (SaveSlots.kt); keep them in step.
//
//   <Files>/B13EBABEBABEBABE/        the slot in use: the profile's folder,
//                                    where the game reads and writes (saves,
//                                    their headers, achievements/)
//   <Files>/save_slots/active        the id of the slot in use
//   <Files>/save_slots/<id>/slot.txt source=<where it came from>, added=<time>
//   <Files>/save_slots/<id>/B13EBABEBABEBABE/   a slot not in use
//
// Before the first slot is added there is no save_slots: the profile's
// folder is the one save, listed as such. Switching moves folders (one
// rename each way), so nothing is copied but the save being added.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace asura::ui {

struct SaveSlot {
  std::string id;                      // folder in save_slots; empty: the save before any slot
  std::string source;                  // where it was added from; empty for the first one
  std::string added;                   // "YYYY-MM-DD HH:MM"; empty for the first one
  bool active = false;                 // the one the game uses
  int number = 1;                      // #1, #2...: in the order added (stays when switching)
  std::filesystem::path save;          // its SAVEDATA.DAT (missing: no save yet)
  std::filesystem::path achievements;  // its unlocks (.toml; missing: none)
};

// The SDK's one profile (B13EBABEBABEBABE, as Xenia's) in `root`.
std::filesystem::path ProfileFolder(const std::filesystem::path& root);
// Where the profile keeps the save, under `root` (the Files folder or a slot).
std::filesystem::path SaveFileIn(const std::filesystem::path& root);

// The save file (SAVEDATA.DAT) in what the player picked or dropped: the file
// itself, or any folder holding one a few levels down (a Files folder,
// Xenia's "content" folder, a profile folder...). The newest if several.
// Empty if none reads as a save of this game.
std::filesystem::path FindSaveFile(const std::filesystem::path& where);

// The slot in use first, then the others, newest added first. Empty if there
// is no slot and no save.
std::vector<SaveSlot> ListSaveSlots(const std::filesystem::path& files);

// Adds the save `file` (and the achievements next to it, if any) as a new
// slot and puts it in use. A save already in the list is put in use instead.
// Empty on success, else what went wrong. *notice: a note for the player.
// `source` is what the player picked (shown as where it came from).
std::string AddSaveSlot(const std::filesystem::path& file, const std::filesystem::path& source,
                        const std::filesystem::path& files, std::string* notice);
// Puts slot `id` in use (the one in use goes back to its slot).
std::string UseSaveSlot(const std::filesystem::path& files, const std::string& id);
// Deletes a slot that isn't in use.
std::string DeleteSaveSlot(const std::filesystem::path& files, const std::string& id);

// Unlocked achievements in a profile's .toml (its [unlocked.<id>] entries).
int CountUnlocked(const std::filesystem::path& toml);

}  // namespace asura::ui
