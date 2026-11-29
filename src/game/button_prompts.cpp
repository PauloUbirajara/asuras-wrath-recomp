#include "button_prompts.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <vector>

#include <rex/logging.h>
#include <rex/runtime.h>

#include "../platform/platform.h"
#include "../ui/game_assets.h"
#include "game_files.h"
#include "xxx_package.h"

extern "C" unsigned char* stbi_load_from_memory(const unsigned char* buffer, int len, int* x,
                                                int* y, int* channels_in_file, int desired_channels);
extern "C" void stbi_image_free(void* retval_from_stbi_load);

namespace asura::game {
namespace {

namespace fs = std::filesystem;

// Bump to rebuild the packages after a change here.
constexpr int kVersion = 3;  // 3: the summary's fields after the chunk table kept
constexpr const char* kCooked = "BCGame/CookedXbox360";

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

// The package as one uncompressed body the game loads as is: chunked
// packages keep their summary with the chunk table taken out (the bytes it
// held go just before the name table, so every offset stays the same).
bool LoadPackage(const fs::path& path, std::vector<uint8_t>& body, std::string* error) {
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

bool WriteFile(const fs::path& path, const std::vector<uint8_t>& data) {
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

// --- Package exports -----------------------------------------------------------

class Package {
 public:
  explicit Package(std::vector<uint8_t>& body) : d_(body) {}

  bool Parse() {
    if (Be32(d_, 0) != 0x9E2A83C1) return false;
    size_t p = 12;
    const int32_t folder_len = I32(p);
    p += 4 + (folder_len < 0 ? size_t(-folder_len) * 2 : size_t(folder_len)) + 4;
    const int32_t name_count = I32(p), name_offset = I32(p + 4);
    const int32_t export_count = I32(p + 8), export_offset = I32(p + 12);
    const int32_t import_count = I32(p + 16), import_offset = I32(p + 20);
    p = size_t(name_offset);
    for (int32_t i = 0; i < name_count && ok_; ++i) {
      names_.push_back(String(p));
      p += 8;
    }
    p = size_t(import_offset);
    for (int32_t i = 0; i < import_count && ok_; ++i, p += 28) {
      imports_.push_back(Name(I32(p + 20), I32(p + 24)));
    }
    p = size_t(export_offset);
    for (int32_t i = 0; i < export_count && ok_; ++i) {
      Export e;
      e.class_index = I32(p);
      e.outer = I32(p + 8);
      e.name = Name(I32(p + 12), I32(p + 16));
      e.size = I32(p + 32);
      e.offset = I32(p + 36);
      const int32_t net = I32(p + 44);
      p += 48 + size_t(std::max(net, 0)) * 4 + 20;
      exports_.push_back(std::move(e));
    }
    return ok_ && p <= d_.size();
  }

  struct Export {
    int32_t class_index = 0, outer = 0, size = 0, offset = 0;
    std::string name;
  };
  const std::vector<Export>& exports() const { return exports_; }

  std::string ClassName(const Export& e) const {
    if (e.class_index < 0 && size_t(-e.class_index) <= imports_.size()) {
      return imports_[size_t(-e.class_index) - 1];
    }
    if (e.class_index > 0 && size_t(e.class_index) <= exports_.size()) {
      return exports_[size_t(e.class_index) - 1].name;
    }
    return "Class";
  }
  std::string Path(const Export& e) const {
    std::string path = e.name;
    for (int32_t outer = e.outer; outer > 0 && size_t(outer) <= exports_.size();) {
      const Export& o = exports_[size_t(outer) - 1];
      path = o.name + "." + path;
      outer = o.outer;
    }
    return path;
  }

  // A Texture2D's mip 0, where it sits in the body.
  struct Texture {
    std::string format;
    int width = 0, height = 0;
    size_t mip_at = 0, mip_size = 0;
  };
  bool ReadTexture(const Export& e, Texture& t) {
    size_t p = size_t(e.offset) + 4;
    const size_t end = size_t(e.offset) + size_t(e.size);
    while (ok_ && p + 24 <= end) {
      const std::string name = Name(I32(p), I32(p + 4));
      p += 8;
      if (name == "None") break;
      const std::string type = Name(I32(p), I32(p + 4));
      const int32_t size = I32(p + 8);
      p += 16;
      if (type == "BoolProperty") {
        p += 1;
        continue;
      }
      if (type == "StructProperty" || type == "ByteProperty") p += 8;
      if (name == "SizeX" && size == 4) t.width = I32(p);
      if (name == "SizeY" && size == 4) t.height = I32(p);
      if (name == "Format" && size == 8) t.format = Name(I32(p), I32(p + 4));
      p += size_t(std::max(size, 0));
    }
    // Source art (a bulk data block), the mip count, then mip 0's block.
    auto bulk = [&](size_t& at, size_t& data_at, size_t& data_size) {
      const uint32_t flags = Be32(d_, at);
      const int32_t size = I32(at + 8);
      at += 16;
      data_at = at, data_size = 0;
      if (!(flags & 0x21) && size > 0) data_size = size_t(size), at += size_t(size);
    };
    size_t data_at = 0, data_size = 0;
    bulk(p, data_at, data_size);
    if (I32(p) < 1) return false;
    p += 4;
    bulk(p, t.mip_at, t.mip_size);
    return ok_ && t.mip_size && t.mip_at + t.mip_size <= end && t.width > 0 && t.height > 0;
  }

 private:
  int32_t I32(size_t at) {
    if (at + 4 > d_.size()) ok_ = false;
    return int32_t(Be32(d_, at));
  }
  std::string String(size_t& p) {
    const int32_t n = I32(p);
    p += 4;
    std::string s;
    if (n > 0 && p + size_t(n) <= d_.size()) {
      s.assign(reinterpret_cast<const char*>(&d_[p]), size_t(n));
      p += size_t(n);
    } else if (n < 0 && p + size_t(-n) * 2 <= d_.size()) {
      for (int32_t i = 0; i < -n; ++i) s += char(d_[p + size_t(i) * 2 + 1]);
      p += size_t(-n) * 2;
    } else if (n) {
      ok_ = false;
    }
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
  }
  std::string Name(int32_t index, int32_t number) const {
    std::string n = index >= 0 && size_t(index) < names_.size() ? names_[size_t(index)] : "?";
    return number ? n + "_" + std::to_string(number - 1) : n;
  }

  std::vector<uint8_t>& d_;
  std::vector<std::string> names_, imports_;
  std::vector<Export> exports_;
  bool ok_ = true;
};

// --- Xbox 360 DXT5 -------------------------------------------------------------

// Byte offset of 16-byte block (x, y) in a tiled surface `pitch` blocks wide.
size_t TiledOffset(uint32_t x, uint32_t y, uint32_t pitch) {
  constexpr uint32_t log_bpb = 4;
  const uint32_t macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (log_bpb + 7);
  const uint32_t micro = ((x & 7) + ((y & 0xE) << 2)) << log_bpb;
  const uint32_t offset = macro + ((micro & ~0xFu) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FFu) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

uint16_t To565(const int c[3]) {
  return uint16_t((std::clamp(c[0], 0, 255) * 31 + 127) / 255 << 11 |
                  (std::clamp(c[1], 0, 255) * 63 + 127) / 255 << 5 |
                  (std::clamp(c[2], 0, 255) * 31 + 127) / 255);
}
void From565(uint16_t v, int c[3]) {
  const int r = v >> 11, g = v >> 5 & 63, b = v & 31;
  c[0] = r << 3 | r >> 2, c[1] = g << 2 | g >> 4, c[2] = b << 3 | b >> 2;
}

// One 4x4 RGBA block as BC3 (little-endian words; the Xbox swaps them after).
std::array<uint8_t, 16> EncodeBlock(const uint8_t px[16][4]) {
  std::array<uint8_t, 16> out{};
  // Alpha: 8 levels between the block's min and max.
  int amin = 255, amax = 0;
  for (int i = 0; i < 16; ++i) amin = std::min<int>(amin, px[i][3]), amax = std::max<int>(amax, px[i][3]);
  out[0] = uint8_t(amax), out[1] = uint8_t(amin);
  if (amax > amin) {
    int levels[8] = {amax, amin};
    for (int i = 1; i < 7; ++i) levels[i + 1] = ((7 - i) * amax + i * amin) / 7;
    uint64_t bits = 0;
    for (int i = 0; i < 16; ++i) {
      int best = 0, best_d = 1 << 30;
      for (int l = 0; l < 8; ++l) {
        const int d = std::abs(levels[l] - px[i][3]);
        if (d < best_d) best = l, best_d = d;
      }
      bits |= uint64_t(best) << (3 * i);
    }
    for (int i = 0; i < 6; ++i) out[2 + i] = uint8_t(bits >> (8 * i));
  }
  // Colour: the bounding box's diagonal along the colours' main direction,
  // inset a little, as the two end points.
  int lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0}, mean[3] = {0, 0, 0};
  for (int i = 0; i < 16; ++i) {
    for (int c = 0; c < 3; ++c) {
      lo[c] = std::min<int>(lo[c], px[i][c]), hi[c] = std::max<int>(hi[c], px[i][c]);
      mean[c] += px[i][c];
    }
  }
  for (int c = 0; c < 3; ++c) mean[c] = (mean[c] + 8) / 16;
  int cov_rg = 0, cov_rb = 0;
  for (int i = 0; i < 16; ++i) {
    cov_rg += (px[i][0] - mean[0]) * (px[i][1] - mean[1]);
    cov_rb += (px[i][0] - mean[0]) * (px[i][2] - mean[2]);
  }
  if (cov_rg < 0) std::swap(lo[1], hi[1]);
  if (cov_rb < 0) std::swap(lo[2], hi[2]);
  for (int c = 0; c < 3; ++c) {
    const int inset = (hi[c] - lo[c]) / 16;
    hi[c] -= inset, lo[c] += inset;
  }
  uint16_t c0 = To565(hi), c1 = To565(lo);
  if (c0 < c1) std::swap(c0, c1);
  out[8] = uint8_t(c0), out[9] = uint8_t(c0 >> 8), out[10] = uint8_t(c1), out[11] = uint8_t(c1 >> 8);
  if (c0 == c1) return out;  // indices 0
  int pal[4][3];
  From565(c0, pal[0]);
  From565(c1, pal[1]);
  for (int c = 0; c < 3; ++c) {
    pal[2][c] = (2 * pal[0][c] + pal[1][c]) / 3;
    pal[3][c] = (pal[0][c] + 2 * pal[1][c]) / 3;
  }
  uint32_t bits = 0;
  for (int i = 0; i < 16; ++i) {
    int best = 0, best_d = 1 << 30;
    for (int k = 0; k < 4; ++k) {
      int d = 0;
      for (int c = 0; c < 3; ++c) d += (pal[k][c] - px[i][c]) * (pal[k][c] - px[i][c]);
      if (d < best_d) best = k, best_d = d;
    }
    bits |= uint32_t(best) << (2 * i);
  }
  for (int i = 0; i < 4; ++i) out[12 + i] = uint8_t(bits >> (8 * i));
  return out;
}

// RGBA (`w` x `h`) into the texture's mip 0 (`tw` x `th`, scaled to fit),
// tiled and byte-swapped as the Xbox 360 reads it.
bool WriteDxt5(const uint8_t* rgba, int w, int h, int tw, int th, uint8_t* mip, size_t mip_size) {
  const uint32_t wb = uint32_t(tw + 3) / 4, hb = uint32_t(th + 3) / 4;
  const uint32_t pitch = (wb + 31) & ~31u, rows = (hb + 31) & ~31u;
  if (size_t(pitch) * rows * 16 > mip_size) return false;
  for (uint32_t by = 0; by < hb; ++by) {
    for (uint32_t bx = 0; bx < wb; ++bx) {
      uint8_t px[16][4];
      for (int i = 0; i < 16; ++i) {
        const int x = std::min<int>(int(bx * 4) + (i & 3), tw - 1);
        const int y = std::min<int>(int(by * 4) + (i >> 2), th - 1);
        const int sx = x * w / tw, sy = y * h / th;
        std::memcpy(px[i], rgba + (size_t(sy) * size_t(w) + size_t(sx)) * 4, 4);
      }
      const std::array<uint8_t, 16> block = EncodeBlock(px);
      uint8_t* dst = mip + TiledOffset(bx, by, pitch);
      for (int i = 0; i < 16; i += 2) dst[i] = block[i + 1], dst[i + 1] = block[i];
    }
  }
  return true;
}

// RGBA pixels of a .png; empty if it can't be read.
std::vector<uint8_t> LoadImage(const fs::path& path, int& w, int& h) {
  const std::vector<uint8_t> file = ReadFile(path);
  if (file.empty()) return {};
  int channels = 0;
  uint8_t* rgba = stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &channels, 4);
  if (!rgba) return {};
  std::vector<uint8_t> out(rgba, rgba + size_t(w) * size_t(h) * 4);
  stbi_image_free(rgba);
  return out;
}

// The PS3 image for an Xbox 360 texture of Startup's button set, if any.
fs::path Ps3Image(const fs::path& folder, const std::string& path, const std::string& name) {
  if (path.rfind("ButtonsXenon.", 0) != 0 && path.rfind("UI_Xenon.", 0) != 0) return {};
  std::string ps3 = name;
  if (const size_t at = ps3.find("Xenon"); at != std::string::npos) ps3.replace(at, 5, "PS3");
  std::error_code ec;
  const fs::path image = folder / (ps3 + ".png");
  return fs::is_regular_file(image, ec) ? image : fs::path();
}

// A file time as a plain number (Android's clock counts in 128 bits).
long long Ticks(fs::file_time_type t) {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count());
}

std::string Stamp(const fs::path& game_data, const fs::path& images) {
  std::ostringstream s;
  s << "version=" << kVersion << "\nimages=" << images.string() << "\n";
  std::error_code ec;
  for (const char* name : {"Startup.xxx", "Huds_SF.xxx", "BCGame.xxx"}) {
    const fs::path p = game_data / kCooked / name;
    s << name << "=" << fs::file_size(p, ec) << ","
      << Ticks(fs::last_write_time(p, ec)) << "\n";
  }
  std::map<std::string, std::string> files;
  for (const auto& entry :
       fs::recursive_directory_iterator(images.empty() ? fs::path(".nothing") : images, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    files[fs::relative(entry.path(), images, ec).string()] =
        std::to_string(entry.file_size(ec)) + "," +
        std::to_string(Ticks(entry.last_write_time(ec)));
  }
  for (const auto& [name, info] : files) s << name << "=" << info << "\n";
  return s.str();
}

bool HasPs3ButtonImages(const fs::path& folder) {
  return !folder.empty() && !Ps3Image(folder, "ButtonsXenon.Buttons_I11", "Buttons_I11").empty();
}

// Atlases the Xbox 360 game ships with the PS3 icons in one half: the PS3
// half is copied over the Xbox half it shows (whole DXT blocks, no
// re-encoding).
struct AtlasSwap {
  const char* package;
  const char* texture;
  int width, height;
  uint32_t from_row, to_row, rows;  // in 4x4 blocks
};
constexpr AtlasSwap kAtlasSwaps[] = {
    // The menus' help bar: A B X Y LB RB LT RT / LS RS pad START BACK above
    // cross circle square triangle L1 R1 L2 R2 / L R pad START SELECT.
    {"BCGame.xxx", "Common.Common_I61", 256, 128, 16, 0, 16},
    // A HUD prompt: LB above L1.
    {"Huds_SF.xxx", "Huds.Huds_I67", 128, 64, 8, 0, 8},
};

bool SwapAtlas(std::vector<uint8_t>& body, const AtlasSwap& swap) {
  Package package(body);
  if (!package.Parse()) return false;
  for (const auto& e : package.exports()) {
    Package::Texture t;
    if (package.Path(e) != swap.texture || !package.ReadTexture(e, t)) continue;
    const uint32_t wb = uint32_t(swap.width) / 4, pitch = (wb + 31) & ~31u;
    const uint32_t hb = (uint32_t(swap.height) / 4 + 31) & ~31u;
    if (t.format != "PF_DXT5" || t.width != swap.width || t.height != swap.height ||
        t.mip_size < size_t(pitch) * hb * 16) {
      return false;
    }
    uint8_t* mip = &body[t.mip_at];
    for (uint32_t y = 0; y < swap.rows; ++y) {
      for (uint32_t x = 0; x < wb; ++x) {
        std::memcpy(mip + TiledOffset(x, swap.to_row + y, pitch),
                    mip + TiledOffset(x, swap.from_row + y, pitch), 16);
      }
    }
    return true;
  }
  return false;
}

// Startup's QTE prompts from the PS3 images; returns how many were replaced.
int ReplaceQtePrompts(std::vector<uint8_t>& startup, const fs::path& images) {
  Package package(startup);
  if (!package.Parse()) return 0;
  int replaced = 0, missing = 0;
  for (const auto& e : package.exports()) {
    if (package.ClassName(e) != "Texture2D") continue;
    const std::string path = package.Path(e);
    const fs::path image = Ps3Image(images, path, e.name);
    if (image.empty()) {
      if (path.rfind("ButtonsXenon.", 0) == 0 || path.rfind("UI_Xenon.", 0) == 0) ++missing;
      continue;
    }
    Package::Texture t;
    if (!package.ReadTexture(e, t) || t.format != "PF_DXT5") {
      REXLOG_WARN("Button prompts: {} isn't a DXT5 texture; kept", path);
      continue;
    }
    int w = 0, h = 0;
    const std::vector<uint8_t> rgba = LoadImage(image, w, h);
    if (rgba.empty()) {
      REXLOG_WARN("Button prompts: can't read {}", image.string());
      continue;
    }
    if (WriteDxt5(rgba.data(), w, h, t.width, t.height, &startup[t.mip_at], t.mip_size)) {
      ++replaced;
    }
  }
  if (missing) REXLOG_WARN("Button prompts: {} PS3 images missing; those stay Xbox 360", missing);
  return replaced;
}

}  // namespace

std::vector<std::string> BuildPs3ButtonPackages(const fs::path& game_data, const fs::path& images,
                                                const fs::path& out_folder, std::string* error) {
  std::string unused;
  if (!error) error = &unused;
  const bool qte = HasPs3ButtonImages(images);
  std::vector<std::string> names;
  for (const auto& swap : kAtlasSwaps) names.push_back(swap.package);
  if (qte) names.push_back("Startup.xxx");

  const std::string stamp = Stamp(game_data, qte ? images : fs::path());
  std::error_code ec;
  fs::create_directories(out_folder, ec);
  {
    std::ifstream in(out_folder / "stamp.txt", std::ios::binary);
    std::stringstream old;
    old << in.rdbuf();
    bool all = old.str() == stamp;
    for (const auto& name : names) all = all && fs::exists(out_folder / name, ec);
    if (all) return names;
  }
  fs::remove(out_folder / "stamp.txt", ec);
  for (const char* name : {"BCGame.xxx", "Huds_SF.xxx", "Startup.xxx"}) {
    fs::remove(out_folder / name, ec);
  }

  std::vector<std::string> built;
  for (const auto& swap : kAtlasSwaps) {
    std::vector<uint8_t> body;
    if (!LoadPackage(game_data / kCooked / swap.package, body, error)) return {};
    if (!SwapAtlas(body, swap)) {
      REXLOG_WARN("Button prompts: {} not found in {}; it stays Xbox 360", swap.texture,
                  swap.package);
      continue;
    }
    if (!WriteFile(out_folder / swap.package, body)) {
      *error = "can't write to " + out_folder.string();
      return {};
    }
    built.push_back(swap.package);
  }
  int replaced = 0;
  if (qte) {
    std::vector<uint8_t> startup;
    if (!LoadPackage(game_data / kCooked / "Startup.xxx", startup, error)) return {};
    replaced = ReplaceQtePrompts(startup, images);
    if (replaced) {
      if (!WriteFile(out_folder / "Startup.xxx", startup)) {
        *error = "can't write to " + out_folder.string();
        return {};
      }
      built.push_back("Startup.xxx");
    }
  }
  if (built.empty()) {
    *error = "none of the button textures were found";
    return {};
  }
  std::ofstream(out_folder / "stamp.txt", std::ios::binary) << stamp;
  REXLOG_INFO("Button prompts: PS3 packages built ({}; {} QTE textures{})", built.size(), replaced,
              qte ? " from " + images.string() : std::string(", no QTE images"));
  return built;
}

fs::path Ps3ButtonImages() {
  const fs::path exe = asura::platform::ExePath();
  return exe.empty() ? fs::path() : exe.parent_path() / "assets" / "buttons" / "ps3";
}

void ApplyButtonPrompts(rex::Runtime* runtime, uint32_t prompts) {
  if (!runtime || prompts != kButtonsPs3) return;
  const fs::path images = Ps3ButtonImages();
  const fs::path cache = asura::ui::GameCacheRoot();
  if (cache.empty()) return;
  const fs::path folder = cache / "button_prompts_ps3";
  std::string error;
  const std::vector<std::string> names =
      BuildPs3ButtonPackages(runtime->game_data_root(), images, folder, &error);
  if (names.empty()) {
    REXLOG_WARN("Button prompts: staying Xbox 360 ({})", error);
    return;
  }
  const size_t replaced =
      ReplaceGameFiles(runtime, "\\Device\\AsuraButtons", folder, "BCGame\\CookedXbox360", names);
  REXLOG_INFO("Button prompts: PlayStation 3 ({} packages)", replaced);
}

}  // namespace asura::game
