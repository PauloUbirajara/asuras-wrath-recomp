#include "game_check.h"

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <cctype>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>
#include <rex/logging.h>

#include "../platform/platform.h"

namespace asura::game {
namespace fs = std::filesystem;

// --- SHA-1 -----------------------------------------------------------------------

namespace {
inline uint32_t Rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
}  // namespace

Sha1::Sha1() : h_{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0} {}

void Sha1::Block(const uint8_t* p) {
  uint32_t w[80];
  for (int i = 0; i < 16; ++i) {
    w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 |
           p[i * 4 + 3];
  }
  for (int i = 16; i < 80; ++i) w[i] = Rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
  for (int i = 0; i < 80; ++i) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | (~b & d);
      k = 0x5A827999;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDC;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6;
    }
    const uint32_t t = Rotl(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = Rotl(b, 30);
    b = a;
    a = t;
  }
  h_[0] += a;
  h_[1] += b;
  h_[2] += c;
  h_[3] += d;
  h_[4] += e;
}

void Sha1::Update(const void* data, size_t size) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  total_ += size;
  if (used_) {
    const size_t n = std::min(size, sizeof(buffer_) - used_);
    std::memcpy(buffer_ + used_, p, n);
    used_ += n;
    p += n;
    size -= n;
    if (used_ < sizeof(buffer_)) return;
    Block(buffer_);
    used_ = 0;
  }
  for (; size >= 64; p += 64, size -= 64) Block(p);
  std::memcpy(buffer_, p, size);
  used_ = size;
}

std::string Sha1::HexDigest() {
  const uint64_t bits = total_ * 8;
  const uint8_t pad = 0x80;
  Update(&pad, 1);
  const uint8_t zero = 0;
  while (used_ != 56) Update(&zero, 1);
  uint8_t length[8];
  for (int i = 0; i < 8; ++i) length[i] = uint8_t(bits >> (56 - i * 8));
  Update(length, 8);
  std::string hex;
  for (uint32_t h : h_) hex += fmt::format("{:08x}", h);
  return hex;
}

std::string FileSha1(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return {};
  Sha1 sha;
  std::vector<char> chunk(1 << 20);
  while (file) {
    file.read(chunk.data(), std::streamsize(chunk.size()));
    if (file.gcount() > 0) sha.Update(chunk.data(), size_t(file.gcount()));
  }
  if (file.bad()) return {};
  return sha.HexDigest();
}

int64_t FileSeconds(const fs::path& path) {
#ifdef _WIN32
  struct _stat64 st;
  if (_wstat64(path.c_str(), &st) != 0) return 0;
#else
  struct stat st;
  if (::stat(path.c_str(), &st) != 0) return 0;
#endif
  return int64_t(st.st_mtime);
}

// --- Hash store -------------------------------------------------------------------

namespace {
std::string Utf8(const fs::path& path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

fs::path FromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

fs::path CacheFile(const char* name) {
  const fs::path cache = asura::platform::CacheDir();
  return cache.empty() ? fs::path() : cache / name;
}
}  // namespace

std::string GameFolderKey(const fs::path& game_root) {
  std::error_code ec;
  fs::path path = fs::weakly_canonical(game_root, ec);
  if (ec) path = game_root;
  std::string key = Utf8(path);
  while (key.size() > 1 && key.back() == '/') key.pop_back();
  return key;
}

GameHashStore::GameHashStore(const fs::path& game_root) : folder_(GameFolderKey(game_root)) {}

GameHashStore GameHashStore::Load(const fs::path& game_root) {
  GameHashStore store(game_root);
  std::ifstream in(CacheFile("game_hashes.txt"), std::ios::binary);
  std::string line;
  bool ours = false;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("# folder ", 0) == 0) {
      ours = line.substr(9) == store.folder_;
      continue;
    }
    if (!ours || line.empty() || line[0] == '#') continue;
    std::istringstream fields(line);
    std::string sha1, path;
    Entry e;
    if (!(fields >> sha1 >> e.size >> e.seconds)) continue;
    std::getline(fields >> std::ws, path);
    if (sha1.size() != 40 || path.empty()) continue;
    e.sha1 = std::move(sha1);
    store.entries_[path] = std::move(e);
  }
  return store;
}

std::string GameHashStore::Find(const std::string& relative, uint64_t size,
                                int64_t seconds) const {
  const auto it = entries_.find(relative);
  if (it == entries_.end() || it->second.size != size || it->second.seconds != seconds) return {};
  return it->second.sha1;
}

void GameHashStore::Set(const std::string& relative, uint64_t size, int64_t seconds,
                        std::string sha1) {
  entries_[relative] = {size, seconds, std::move(sha1)};
}

bool GameHashStore::Save() const {
  const fs::path path = CacheFile("game_hashes.txt");
  if (path.empty()) return false;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  fs::path temp = path;
  temp += ".new";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << "# game file hashes (src/game/game_check.h): SHA-1, size, modified (s), path\n";
    out << "# folder " << folder_ << "\n";
    for (const auto& [relative, e] : entries_) {
      out << e.sha1 << ' ' << e.size << ' ' << e.seconds << ' ' << relative << '\n';
    }
    if (!out) return false;
  }
  fs::rename(temp, path, ec);
  return !ec;
}

// --- The check ---------------------------------------------------------------------

namespace {

struct Reference {
  std::string sha1;
  uint64_t size = 0;
};

// assets/game_check/reference.txt next to the executable (on Android, the
// APK's assets unpacked into the Files folder: AppFolders.kt).
fs::path ReferenceFile() {
  if (const char* env = std::getenv("ASURA_GAME_REFERENCE"); env && *env) return env;
  const fs::path exe = asura::platform::ExePath();
  return exe.empty() ? fs::path() : exe.parent_path() / "assets" / "game_check" / "reference.txt";
}

std::vector<std::pair<std::string, Reference>> LoadReference(const fs::path& path) {
  std::vector<std::pair<std::string, Reference>> list;
  std::ifstream in(path, std::ios::binary);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    std::istringstream fields(line);
    Reference r;
    std::string relative;
    if (!(fields >> r.sha1 >> r.size)) continue;
    std::getline(fields >> std::ws, relative);
    if (!relative.empty()) list.emplace_back(std::move(relative), std::move(r));
  }
  return list;
}

// BCGame\Xbox360TOC.txt: "<size> <uncompressed> ..\<path from d:> <checksum>".
// Only the BCGame entries: the others (Engine\, Binaries\) are not on the disc.
std::map<std::string, uint64_t> LoadTocSizes(const fs::path& game_root) {
  std::map<std::string, uint64_t> sizes;
  std::ifstream in(game_root / "BCGame" / "Xbox360TOC.txt", std::ios::binary);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    uint64_t size = 0, uncompressed = 0;
    std::string path;
    if (!(fields >> size >> uncompressed >> path)) continue;
    if (path.rfind("..\\", 0) == 0) path = path.substr(3);
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.rfind("BCGame/", 0) == 0) sizes[path] = size;
  }
  return sizes;
}

// Matches the case-insensitive file systems the game was made for: the
// folder's own spelling of each file (BCGame/CookedXbox360/...).
std::string Lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

std::unordered_map<std::string, std::string> FilesByLowerName(const fs::path& game_root) {
  std::unordered_map<std::string, std::string> files;
  std::error_code ec;
  if (fs::is_regular_file(game_root / "default.xex", ec)) files["default.xex"] = "default.xex";
  for (const char* top : {"BCGame", "bcgame"}) {
    if (!fs::is_directory(game_root / top, ec)) continue;
    for (fs::recursive_directory_iterator it(game_root / top, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      const std::string relative = Utf8(it->path().lexically_relative(game_root));
      files.emplace(Lower(relative), relative);
    }
    break;
  }
  return files;
}

std::string Gib(uint64_t bytes) { return fmt::format("{:.1f} GB", double(bytes) / (1 << 30)); }

}  // namespace

void RunGameFileCheck(const fs::path& game_root) {
  static std::mutex running;  // one check at a time
  std::lock_guard lock(running);
  const auto started = std::chrono::steady_clock::now();
  const auto reference = LoadReference(ReferenceFile());
  const auto toc = LoadTocSizes(game_root);
  const auto files = FilesByLowerName(game_root);
  GameHashStore store = GameHashStore::Load(game_root);

  std::vector<std::string> missing, wrong_size, differs, unreadable, toc_size;
  size_t matched = 0, stored = 0, hashed = 0;
  uint64_t hashed_bytes = 0, total_bytes = 0;
  bool xex_differs = false;
  std::set<std::string> listed;
  auto save_now = std::chrono::steady_clock::now();
  for (const auto& [relative, want] : reference) {
    listed.insert(Lower(relative));
    const auto it = files.find(Lower(relative));
    if (it == files.end()) {
      missing.push_back(relative);
      continue;
    }
    const fs::path path = game_root / FromUtf8(it->second);
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    if (ec) {
      unreadable.push_back(it->second);
      continue;
    }
    total_bytes += size;
    if (size != want.size) {
      wrong_size.push_back(fmt::format("{} ({} bytes, the reference's {})", it->second, size, want.size));
      if (relative == "default.xex") xex_differs = true;
      continue;
    }
    const int64_t seconds = FileSeconds(path);
    std::string sha1 = store.Find(it->second, size, seconds);
    if (!sha1.empty()) {
      ++stored;
    } else {
      sha1 = FileSha1(path);
      if (sha1.empty()) {
        unreadable.push_back(it->second);
        continue;
      }
      ++hashed;
      hashed_bytes += size;
      store.Set(it->second, size, seconds, sha1);
      // Kept as it goes: a run that ends early still saves the next one the work.
      if (std::chrono::steady_clock::now() - save_now > std::chrono::seconds(10)) {
        store.Save();
        save_now = std::chrono::steady_clock::now();
      }
    }
    if (sha1 == want.sha1) {
      ++matched;
    } else {
      differs.push_back(fmt::format("{} (SHA-1 {}, the reference's {})", it->second, sha1, want.sha1));
      if (relative == "default.xex") xex_differs = true;
    }
  }
  store.Save();
  // The game's own list of sizes, for any version (and the files the
  // reference does not have).
  for (const auto& [relative, size] : toc) {
    const auto it = files.find(Lower(relative));
    if (it == files.end() || relative == "BCGame/Xbox360TOC.txt") continue;
    std::error_code ec;
    const uint64_t have = fs::file_size(game_root / FromUtf8(it->second), ec);
    if (!ec && have != size) {
      toc_size.push_back(fmt::format("{} ({} bytes, the TOC's {})", it->second, have, size));
    }
  }
  std::vector<std::string> extra;
  for (const auto& [lower, relative] : files) {
    if (!listed.count(lower)) extra.push_back(relative);
  }
  std::sort(extra.begin(), extra.end());

  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::string summary;
  if (reference.empty()) {
    summary = fmt::format("no reference list ({}); only the TOC's sizes checked",
                          ReferenceFile().string());
  } else if (missing.empty() && wrong_size.empty() && differs.empty() && unreadable.empty()) {
    summary = fmt::format("all {} files match the reference copy", matched);
  } else {
    summary = fmt::format("{} of {} files match the reference copy; {} missing, {} of another size, "
                          "{} with other contents, {} unreadable",
                          matched, reference.size(), missing.size(), wrong_size.size(),
                          differs.size(), unreadable.size());
    if (xex_differs) summary += " (default.xex differs: another version or region of the game?)";
  }
  if (!toc_size.empty()) summary += fmt::format("; {} sizes differ from the TOC", toc_size.size());
  const std::string timing = fmt::format("{} in {:.1f} s ({} hashed now, {} from earlier hashes, {})",
                                         Gib(total_bytes), seconds, hashed, stored,
                                         Gib(hashed_bytes));
  REXLOG_INFO("Game files: {}; {}", summary, timing);

  std::string text = "Game file check (src/game/game_check.h)\n";
  text += "Folder: " + GameFolderKey(game_root) + "\n";
  text += "Result: " + summary + "\n";
  text += "Time: " + timing + "\n";
  auto section = [&](const char* title, const std::vector<std::string>& lines, bool log) {
    if (lines.empty()) return;
    text += fmt::format("\n{} ({}):\n", title, lines.size());
    size_t logged = 0;
    for (const auto& line : lines) {
      text += "  " + line + "\n";
      if (log && logged++ < 30) REXLOG_WARN("Game files: {}: {}", title, line);
    }
    if (log && lines.size() > 30) REXLOG_WARN("Game files: {}: {} more in game_check.txt", title, lines.size() - 30);
  };
  section("Missing", missing, true);
  section("Another size than the reference", wrong_size, true);
  section("Other contents than the reference", differs, true);
  section("Unreadable", unreadable, true);
  section("Another size than BCGame/Xbox360TOC.txt", toc_size, true);
  section("Not in the reference", extra, false);
  const fs::path out = CacheFile("game_check.txt");
  if (!out.empty()) {
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    file << text;
  }
}

void StartGameFileCheck(const fs::path& game_root) {
  if (game_root.empty()) return;
  std::thread([game_root] {
    asura::platform::LowerThreadPriority();
    RunGameFileCheck(game_root);
  }).detach();
}

}  // namespace asura::game
