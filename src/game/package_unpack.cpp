#include "package_unpack.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include <rex/logging.h>
#include <rex/runtime.h>

#include "../ui/game_assets.h"
#include "game_files.h"
#include "xxx_package.h"

namespace asura::game {

namespace fs = std::filesystem;

namespace {

// Bump to unpack again after a change in UnpackPackage.
constexpr int kVersion = 1;
constexpr const char* kCooked = "BCGame/CookedXbox360";
constexpr const char* kIndex = "index.txt";

std::vector<uint8_t> ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return in ? std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {}) : std::vector<uint8_t>{};
}

uint32_t Be32(const std::vector<uint8_t>& d, size_t at) {
  return at + 4 <= d.size() ? uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 |
                                  uint32_t(d[at + 2]) << 8 | d[at + 3]
                            : 0;
}
void PutBe32(std::vector<uint8_t>& d, size_t at, uint32_t v) {
  d[at] = uint8_t(v >> 24), d[at + 1] = uint8_t(v >> 16), d[at + 2] = uint8_t(v >> 8),
  d[at + 3] = uint8_t(v);
}

// The UE3 (v841) package summary fields this needs: where the package flags
// and the compressed chunk table are.
struct Summary {
  size_t flags_at = 0;
  size_t chunks_at = 0;  // the chunk count; the compression flags are just before it
  uint32_t name_offset = 0;
};
bool ReadSummary(const std::vector<uint8_t>& f, Summary& s) {
  if (Be32(f, 0) != 0x9E2A83C1 || (Be32(f, 4) & 0xFFFF) != 841) return false;
  size_t p = 12;
  const int32_t folder_len = int32_t(Be32(f, p));
  p += 4 + (folder_len < 0 ? size_t(-folder_len) * 2 : size_t(folder_len));
  s.flags_at = p;
  p += 4;
  s.name_offset = Be32(f, p + 4);
  p += 6 * 4 + 4 + 3 * 4 + 4 + 16;  // tables, depends, guids, thumbnails, guid
  const uint32_t generations = Be32(f, p);
  p += 4 + size_t(generations) * 12 + 4 + 4 + 4;  // engine/cooked version, compression
  s.chunks_at = p;
  return p + 4 <= f.size();
}

// A package in the index: the source's size and time when it was unpacked,
// and whether the copy is there (false: it failed, the game keeps its own).
struct Indexed {
  uintmax_t size = 0;
  int64_t time = 0;
  bool unpacked = false;
};

int64_t SourceTime(const fs::path& path) {
  std::error_code ec;
  const auto t = fs::last_write_time(path, ec);
  return ec ? 0 : int64_t(t.time_since_epoch().count());
}

std::map<std::string, Indexed> ReadIndex(const fs::path& folder) {
  std::map<std::string, Indexed> index;
  std::ifstream in(folder / kIndex);
  std::string line;
  if (!std::getline(in, line) || line != "v" + std::to_string(kVersion)) return index;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    std::string name, state;
    Indexed e;
    if (std::getline(fields, name, '\t') && fields >> e.size >> e.time >> state) {
      e.unpacked = state == "1";
      index[name] = e;
    }
  }
  return index;
}

bool WriteIndex(const fs::path& folder, const std::map<std::string, Indexed>& index) {
  std::string text = "v" + std::to_string(kVersion) + "\n";
  for (const auto& [name, e] : index) {
    text += name + "\t" + std::to_string(e.size) + " " + std::to_string(e.time) + " " +
            (e.unpacked ? "1" : "0") + "\n";
  }
  return WriteFileAtomic(folder / kIndex, std::vector<uint8_t>(text.begin(), text.end()));
}

struct Source {
  std::string name;
  uintmax_t size;
  int64_t time;
};

std::vector<Source> ListPackages(const fs::path& game_data) {
  std::vector<Source> out;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(game_data / kCooked, ec)) {
    std::string ext = entry.path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext != ".xxx" || !entry.is_regular_file(ec)) continue;
    out.push_back({entry.path().filename().string(), entry.file_size(ec), SourceTime(entry.path())});
  }
  std::sort(out.begin(), out.end(), [](const Source& a, const Source& b) { return a.name < b.name; });
  return out;
}

bool UpToDate(const std::map<std::string, Indexed>& index, const Source& s, const fs::path& folder,
              bool* unpacked) {
  const auto it = index.find(s.name);
  if (it == index.end() || it->second.size != s.size || it->second.time != s.time) return false;
  if (it->second.unpacked) {
    std::error_code ec;
    if (!fs::is_regular_file(folder / s.name, ec)) return false;
  }
  if (unpacked) *unpacked = it->second.unpacked;
  return true;
}

}  // namespace

// The package as one uncompressed body the game loads as is: chunked
// packages keep their summary with the chunk table taken out (the bytes it
// held go just before the name table, so every offset stays the same).
bool UnpackPackage(const fs::path& path, std::vector<uint8_t>& body, std::string* error) {
  const std::vector<uint8_t> file = ReadFile(path);
  Summary s;
  if (file.empty()) {
    *error = "can't read " + path.string();
    return false;
  }
  // No plain summary at the start: the whole file is one compressed stream.
  const uint32_t chunks = ReadSummary(file, s) ? Be32(file, s.chunks_at) : 0;
  if (chunks && chunks < 4096) {
    const uint32_t body_offset = Be32(file, s.chunks_at + 4);  // first chunk's uncompressed offset
    body.assign(file.begin(), file.begin() + std::min<size_t>(body_offset, file.size()));
  } else {
    body.clear();  // the whole file is one compressed stream
  }
  mantra_shadergen::PackageStats stats;
  if (!mantra_shadergen::DecompressPackage(file, body, stats) || !ReadSummary(body, s)) {
    *error = "can't decompress " + path.string();
    return false;
  }
  const uint32_t left = Be32(body, s.chunks_at);
  if (chunks && chunks < 4096 && left == chunks) {
    // The file's summary: ... count, the chunk table, then the rest
    // (PackageSource, AdditionalPackagesToCook, TextureAllocations), ending
    // `table` bytes past the first chunk's offset. Uncompressed, the rest
    // takes the table's place and the summary ends at that offset.
    const size_t table = size_t(chunks) * 16;
    const size_t rest = s.chunks_at + 4;
    const size_t body_offset = Be32(file, rest);  // the first chunk's uncompressed offset
    if (body_offset < rest || body_offset + table > file.size() || body_offset > body.size()) {
      *error = "unexpected package summary in " + path.string();
      return false;
    }
    std::memcpy(&body[rest], &file[rest + table], body_offset - rest);
    PutBe32(body, s.flags_at, Be32(body, s.flags_at) & ~0x02000000u);  // PKG_StoreCompressed
    PutBe32(body, s.chunks_at - 4, 0);                                  // compression flags
    PutBe32(body, s.chunks_at, 0);
  } else if (left && left < 4096) {
    const size_t table = size_t(left) * 16;
    PutBe32(body, s.flags_at, Be32(body, s.flags_at) & ~0x02000000u);  // PKG_StoreCompressed
    PutBe32(body, s.chunks_at - 4, 0);                                  // compression flags
    PutBe32(body, s.chunks_at, 0);
    body.erase(body.begin() + s.chunks_at + 4, body.begin() + s.chunks_at + 4 + table);
    body.insert(body.begin() + (s.name_offset - table), table, 0);
  }
  return true;
}

bool WriteFileAtomic(const fs::path& path, const std::vector<uint8_t>& data) {
  const fs::path temp = path.string() + ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    if (!out) return false;
  }
  std::error_code ec;
  fs::rename(temp, path, ec);
  return !ec;
}


fs::path UnpackedPackagesFolder() {
  const fs::path cache = asura::ui::GameCacheRoot();
  return cache.empty() ? fs::path() : cache / "packages";
}

UnpackProgress UnpackedPackagesState(const fs::path& game_data, const fs::path& out_folder) {
  UnpackProgress state;
  const std::vector<Source> sources = ListPackages(game_data);
  const auto index = ReadIndex(out_folder);
  state.total = sources.size();
  for (const Source& s : sources) {
    bool unpacked = false;
    if (!UpToDate(index, s, out_folder, &unpacked)) continue;
    ++state.done;
    if (!unpacked) ++state.failed;
  }
  return state;
}

bool UnpackGamePackages(const fs::path& game_data, const fs::path& out_folder, unsigned threads,
                        const std::function<bool(const UnpackProgress&)>& progress,
                        std::string* error) {
  const std::vector<Source> sources = ListPackages(game_data);
  if (sources.empty()) {
    if (error) *error = "no packages in " + (game_data / kCooked).string();
    return false;
  }
  std::error_code ec;
  fs::create_directories(out_folder, ec);
  std::map<std::string, Indexed> index = ReadIndex(out_folder);
  // Drop what is no longer in the game folder (another game copy, a patch).
  for (auto it = index.begin(); it != index.end();) {
    const bool known = std::any_of(sources.begin(), sources.end(),
                                   [&](const Source& s) { return s.name == it->first; });
    if (known) {
      ++it;
    } else {
      fs::remove(out_folder / it->first, ec);
      it = index.erase(it);
    }
  }

  UnpackProgress state;
  state.total = sources.size();
  std::vector<const Source*> todo;
  for (const Source& s : sources) {
    bool unpacked = false;
    if (UpToDate(index, s, out_folder, &unpacked)) {
      ++state.done;
      if (!unpacked) ++state.failed;
    } else {
      todo.push_back(&s);
    }
  }
  // Biggest first, so one big package doesn't finish alone at the end.
  std::sort(todo.begin(), todo.end(), [](const Source* a, const Source* b) { return a->size > b->size; });

  std::mutex mutex;  // index, state, progress, write_error
  std::atomic<size_t> next{0};
  std::atomic<bool> stop{false};
  std::string write_error;
  if (progress && !progress(state)) return false;
  const auto start = std::chrono::steady_clock::now();
  auto work = [&] {
    std::vector<uint8_t> body;
    for (size_t i; !stop && (i = next.fetch_add(1)) < todo.size();) {
      const Source& s = *todo[i];
      std::string why;
      body.clear();
      bool ok = UnpackPackage(game_data / kCooked / s.name, body, &why);
      if (ok && !WriteFileAtomic(out_folder / s.name, body)) {
        std::lock_guard<std::mutex> lock(mutex);
        write_error = "cannot write " + (out_folder / s.name).string() + " (disk full?)";
        stop = true;
        break;
      }
      if (!ok) REXLOG_WARN("Packages: {} stays compressed ({})", s.name, why);
      std::lock_guard<std::mutex> lock(mutex);
      index[s.name] = {s.size, s.time, ok};
      ++state.done;
      if (ok) {
        state.bytes_in += s.size;
        state.bytes_out += body.size();
      } else {
        ++state.failed;
      }
      if (progress && !progress(state)) stop = true;
    }
  };
  std::vector<std::thread> pool;
  for (unsigned t = 1; t < std::max(1u, threads); ++t) pool.emplace_back(work);
  work();
  for (std::thread& t : pool) t.join();
  WriteIndex(out_folder, index);
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  REXLOG_INFO("Packages: {} of {} unpacked ({} kept compressed), {:.0f} MB -> {:.0f} MB this time in {:.1f} s",
              state.done - state.failed, state.total, state.failed, state.bytes_in / 1e6,
              state.bytes_out / 1e6, seconds);
  if (!write_error.empty()) {
    if (error) *error = write_error;
    return false;
  }
  return !stop;
}

size_t ApplyUnpackedPackages(rex::Runtime* runtime) {
  if (!runtime) return 0;
  const fs::path folder = UnpackedPackagesFolder();
  if (folder.empty()) return 0;
  const fs::path game_data = runtime->game_data_root();
  const auto index = ReadIndex(folder);
  if (index.empty()) return 0;
  std::vector<std::string> names;
  for (const Source& s : ListPackages(game_data)) {
    bool unpacked = false;
    if (UpToDate(index, s, folder, &unpacked) && unpacked) names.push_back(s.name);
  }
  if (names.empty()) return 0;
  const auto start = std::chrono::steady_clock::now();
  const size_t replaced =
      ReplaceGameFiles(runtime, "\\Device\\AsuraPackages", folder, "BCGame\\CookedXbox360", names);
  REXLOG_INFO("Packages: {} unpacked copies in use ({:.0f} ms)", replaced,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
  return replaced;
}

}  // namespace asura::game
