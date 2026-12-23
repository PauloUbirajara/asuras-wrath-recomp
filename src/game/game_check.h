// The game file check: is the player's copy of the game the one we test with?
//
// assets/game_check/reference.txt (tools/make_game_reference.py) lists the
// SHA-1 and size of every file of a known-good copy (Asura's Wrath (World)):
// default.xex and BCGame/. The check compares the game folder with it, and
// the sizes with the game's own BCGame\Xbox360TOC.txt (which has no hashes,
// but holds for any version), then logs what differs and writes it to
// <cache>/game_check.txt, which the report zip includes. Nothing is shown in
// the launcher: it is for the reports of debug runs.
//
// Hashing 6 GB takes a while, so the hashes are kept in
// <cache>/game_hashes.txt with each file's size and time: a file whose size
// and time are unchanged is not read again. The launcher's disc image
// extraction (desktop and Android) hashes what it writes and stores it there
// too, so the first debug run after it reads nothing.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace asura::game {

class Sha1 {
 public:
  Sha1();
  void Update(const void* data, size_t size);
  std::string HexDigest();  // once, after the last Update

 private:
  void Block(const uint8_t* block);
  uint32_t h_[5];
  uint8_t buffer_[64];
  size_t used_ = 0;
  uint64_t total_ = 0;
};

// The SHA-1 of a file (empty if it cannot be read).
std::string FileSha1(const std::filesystem::path& path);

// The file's modification time in seconds since 1970 (0 if unknown): the
// same number Android's File.lastModified() / 1000 gives.
int64_t FileSeconds(const std::filesystem::path& path);

// <cache>/game_hashes.txt: the hashes of one game folder's files.
//   # folder <path>
//   <sha1> <size> <seconds> <path from the game folder, with />
class GameHashStore {
 public:
  // The stored hashes for `game_root` (none if they are another folder's).
  static GameHashStore Load(const std::filesystem::path& game_root);
  explicit GameHashStore(const std::filesystem::path& game_root);
  // The stored hash of `relative`, if its size and time are still these.
  std::string Find(const std::string& relative, uint64_t size, int64_t seconds) const;
  void Set(const std::string& relative, uint64_t size, int64_t seconds, std::string sha1);
  bool Save() const;  // written to a new file, then renamed over the old one

 private:
  struct Entry {
    uint64_t size = 0;
    int64_t seconds = 0;
    std::string sha1;
  };
  std::string folder_;
  std::map<std::string, Entry> entries_;
};

// The folder as the hash store names it (both launchers write it this way).
std::string GameFolderKey(const std::filesystem::path& game_root);

// Compares the game folder with the reference list and the TOC, hashing the
// files the store has no hash for; logs the result and writes
// <cache>/game_check.txt. Blocks (minutes, for a whole game nobody hashed).
void RunGameFileCheck(const std::filesystem::path& game_root);

// RunGameFileCheck on a low-priority thread of its own (debug runs).
void StartGameFileCheck(const std::filesystem::path& game_root);

}  // namespace asura::game
