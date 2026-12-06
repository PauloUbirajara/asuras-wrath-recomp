// Settings > Backup: the launcher's settings, saves, cache, game files and
// add-ons in one .zip, and back.
//
// Inside the zip:
//   launcher.cfg                 the settings (LauncherSettings::Serialize)
//   files/B13EBABEBABEBABE/...   saves: the profile in use and the parked
//   files/save_slots/...         save slots (save_slots.h)
//   files/cache/...              the cache (shader cache, pipelines, UI art)
//   files/0000000000000000/...   the add-ons (dlc.h)
//   game/...                     the game folder (default.xex and the rest)
// Large files are stored as they are (the game and add-ons are already
// packed), small ones deflated; zip64 past 4 GB. Written and read a piece at a
// time, so a backup of the whole game (gigabytes) never sits in memory.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace asura::ui {

enum BackupPart { kBackupSettings, kBackupSaves, kBackupCache, kBackupGame, kBackupDlc, kBackupParts };

struct BackupParts {
  bool on[kBackupParts] = {true, true, true, true, true};
  bool any() const {
    for (bool b : on) if (b) return true;
    return false;
  }
};

// How much each part holds now (bytes and files; settings: the file's size).
struct BackupSizes {
  uint64_t bytes[kBackupParts] = {};
  uint64_t files[kBackupParts] = {};
};
BackupSizes MeasureBackup(const std::filesystem::path& files_dir,
                          const std::filesystem::path& game_dir, size_t settings_size);

// Shared with the worker: how far it got, and a request to stop.
struct BackupProgress {
  std::atomic<uint64_t> done_bytes{0}, total_bytes{0};
  std::atomic<bool> cancel{false};
  std::mutex mutex;
  std::string current;  // under mutex: the file being copied
};

// Writes the chosen parts to `zip` (through zip.part, renamed when complete).
bool WriteBackup(const std::filesystem::path& zip, const BackupParts& parts,
                 const std::string& settings_text, const std::filesystem::path& files_dir,
                 const std::filesystem::path& game_dir, BackupProgress* progress,
                 std::string* error);

// Which parts a backup zip has, and how large each is in it (unpacked).
// False if it isn't one.
bool ReadBackupParts(const std::filesystem::path& zip, BackupParts* present, BackupSizes* sizes,
                     std::string* error);

// Puts the chosen parts of a backup back: files/ into files_dir, game/ into
// game_dir, launcher.cfg to settings_out (for the caller to merge). Files
// already there are replaced; others are left alone.
bool RestoreBackup(const std::filesystem::path& zip, const BackupParts& parts,
                   const std::filesystem::path& files_dir, const std::filesystem::path& game_dir,
                   const std::filesystem::path& settings_out, BackupProgress* progress,
                   std::string* error);

}  // namespace asura::ui
