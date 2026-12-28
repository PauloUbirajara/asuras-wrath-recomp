#include "button_prompts.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>

#include "../input/active_device.h"
#include "../input/control_scheme.h"
#include "../platform/platform.h"
#include "../ui/game_assets.h"
#include "game_files.h"
#include "package_unpack.h"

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
    if (!UnpackPackage(game_data / kCooked / swap.package, body, error)) return {};
    if (!SwapAtlas(body, swap)) {
      REXLOG_WARN("Button prompts: {} not found in {}; it stays Xbox 360", swap.texture,
                  swap.package);
      continue;
    }
    if (!WriteFileAtomic(out_folder / swap.package, body)) {
      *error = "can't write to " + out_folder.string();
      return {};
    }
    built.push_back(swap.package);
  }
  int replaced = 0;
  if (qte) {
    std::vector<uint8_t> startup;
    if (!UnpackPackage(game_data / kCooked / "Startup.xxx", startup, error)) return {};
    replaced = ReplaceQtePrompts(startup, images);
    if (replaced) {
      if (!WriteFileAtomic(out_folder / "Startup.xxx", startup)) {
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

// --- Keyboard prompts ------------------------------------------------------------

namespace asura::game {
namespace {

struct Rgba {
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  uint8_t* at(int x, int y) { return &px[(size_t(y) * size_t(w) + size_t(x)) * 4]; }
  const uint8_t* at(int x, int y) const { return &px[(size_t(y) * size_t(w) + size_t(x)) * 4]; }
};

// One BC3 block (little-endian words) into 4x4 RGBA.
void DecodeBlock(const uint8_t b[16], uint8_t out[16][4]) {
  int alpha[8] = {b[0], b[1]};
  if (b[0] > b[1]) {
    for (int i = 1; i < 7; ++i) alpha[i + 1] = ((7 - i) * b[0] + i * b[1]) / 7;
  } else {
    for (int i = 1; i < 5; ++i) alpha[i + 1] = ((5 - i) * b[0] + i * b[1]) / 5;
    alpha[6] = 0, alpha[7] = 255;
  }
  uint64_t abits = 0;
  for (int i = 0; i < 6; ++i) abits |= uint64_t(b[2 + i]) << (8 * i);
  int pal[4][3];
  From565(uint16_t(b[8] | b[9] << 8), pal[0]);
  From565(uint16_t(b[10] | b[11] << 8), pal[1]);
  for (int c = 0; c < 3; ++c) {
    pal[2][c] = (2 * pal[0][c] + pal[1][c]) / 3;
    pal[3][c] = (pal[0][c] + 2 * pal[1][c]) / 3;
  }
  const uint32_t cbits = uint32_t(b[12] | b[13] << 8 | b[14] << 16 | uint32_t(b[15]) << 24);
  for (int i = 0; i < 16; ++i) {
    const int k = int(cbits >> (2 * i)) & 3;
    for (int c = 0; c < 3; ++c) out[i][c] = uint8_t(pal[k][c]);
    out[i][3] = uint8_t(alpha[(abits >> (3 * i)) & 7]);
  }
}

// A tiled, byte-swapped DXT5 level (as WriteDxt5 writes it) into RGBA.
Rgba DecodeDxt5(const uint8_t* mip, int w, int h) {
  Rgba img;
  img.w = w, img.h = h;
  img.px.assign(size_t(w) * size_t(h) * 4, 0);
  const uint32_t wb = uint32_t(w + 3) / 4, hb = uint32_t(h + 3) / 4, pitch = (wb + 31) & ~31u;
  for (uint32_t by = 0; by < hb; ++by) {
    for (uint32_t bx = 0; bx < wb; ++bx) {
      const uint8_t* src = mip + TiledOffset(bx, by, pitch);
      uint8_t block[16], px[16][4];
      for (int i = 0; i < 16; i += 2) block[i] = src[i + 1], block[i + 1] = src[i];
      DecodeBlock(block, px);
      for (int i = 0; i < 16; ++i) {
        const int x = int(bx * 4) + (i & 3), y = int(by * 4) + (i >> 2);
        if (x < w && y < h) std::memcpy(img.at(x, y), px[i], 4);
      }
    }
  }
  return img;
}

// Cropped to its visible pixels.
Rgba Trim(const Rgba& in) {
  int x0 = in.w, y0 = in.h, x1 = 0, y1 = 0;
  for (int y = 0; y < in.h; ++y) {
    for (int x = 0; x < in.w; ++x) {
      if (in.at(x, y)[3] > 8) x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x + 1), y1 = std::max(y1, y + 1);
    }
  }
  if (x1 <= x0) return in;
  Rgba out;
  out.w = x1 - x0, out.h = y1 - y0;
  out.px.resize(size_t(out.w) * size_t(out.h) * 4);
  for (int y = 0; y < out.h; ++y) std::memcpy(out.at(0, y), in.at(x0, y0 + y), size_t(out.w) * 4);
  return out;
}

// Scaled to w x h: each pixel the (alpha-weighted) mean of a grid of samples.
Rgba Resize(const Rgba& in, int w, int h) {
  Rgba out;
  out.w = std::max(w, 1), out.h = std::max(h, 1);
  out.px.assign(size_t(out.w) * size_t(out.h) * 4, 0);
  const int nx = std::max(1, (in.w + out.w - 1) / out.w) * 2;
  const int ny = std::max(1, (in.h + out.h - 1) / out.h) * 2;
  for (int y = 0; y < out.h; ++y) {
    for (int x = 0; x < out.w; ++x) {
      double acc[4] = {};
      for (int j = 0; j < ny; ++j) {
        const int sy = std::min(in.h - 1, int((y + (j + 0.5) / ny) * in.h / out.h));
        for (int i = 0; i < nx; ++i) {
          const int sx = std::min(in.w - 1, int((x + (i + 0.5) / nx) * in.w / out.w));
          const uint8_t* p = in.at(sx, sy);
          for (int c = 0; c < 3; ++c) acc[c] += p[c] * p[3];
          acc[3] += p[3];
        }
      }
      uint8_t* o = out.at(x, y);
      for (int c = 0; c < 3; ++c) o[c] = acc[3] > 0 ? uint8_t(acc[c] / acc[3] + 0.5) : 0;
      o[3] = uint8_t(acc[3] / (nx * ny) + 0.5);
    }
  }
  return out;
}

// `src` over `dst` at (ox, oy).
void Over(Rgba& dst, const Rgba& src, int ox, int oy) {
  for (int y = 0; y < src.h; ++y) {
    for (int x = 0; x < src.w; ++x) {
      const int dx = ox + x, dy = oy + y;
      if (dx < 0 || dy < 0 || dx >= dst.w || dy >= dst.h) continue;
      const uint8_t* s = src.at(x, y);
      uint8_t* d = dst.at(dx, dy);
      const double sa = s[3] / 255.0, da = d[3] / 255.0, a = sa + da * (1 - sa);
      if (a <= 0) continue;
      for (int c = 0; c < 3; ++c) d[c] = uint8_t((s[c] * sa + d[c] * da * (1 - sa)) / a + 0.5);
      d[3] = uint8_t(a * 255 + 0.5);
    }
  }
}

// A dark halo the shape of `key` (grown 2 pixels, softened), to keep a white
// key readable on bright art.
Rgba Shadow(const Rgba& key) {
  Rgba grown = key;
  for (int y = 0; y < key.h; ++y) {
    for (int x = 0; x < key.w; ++x) {
      int a = 0;
      for (int j = -2; j <= 2; ++j) {
        for (int i = -2; i <= 2; ++i) {
          const int sx = x + i, sy = y + j;
          if (sx >= 0 && sy >= 0 && sx < key.w && sy < key.h) a = std::max<int>(a, key.at(sx, sy)[3]);
        }
      }
      grown.at(x, y)[3] = uint8_t(a);
    }
  }
  Rgba out = grown;
  for (int y = 0; y < key.h; ++y) {
    for (int x = 0; x < key.w; ++x) {
      int sum = 0, n = 0;
      for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
          const int sx = x + i, sy = y + j;
          if (sx >= 0 && sy >= 0 && sx < key.w && sy < key.h) sum += grown.at(sx, sy)[3], ++n;
        }
      }
      uint8_t* o = out.at(x, y);
      o[0] = 20, o[1] = 10, o[2] = 10, o[3] = uint8_t(sum / n * 200 / 255);
    }
  }
  return out;
}

// The letters (light, unsaturated pixels, grown 2) in the rect painted over
// from their surroundings, ring by ring.
void EraseLetters(Rgba& img, int x0, int y0, int x1, int y1) {
  std::vector<uint8_t> letter(size_t(img.w) * size_t(img.h), 0), mask = letter;
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const uint8_t* p = img.at(x, y);
      const int lo = std::min({p[0], p[1], p[2]}), hi = std::max({p[0], p[1], p[2]});
      if (p[3] > 120 && lo > 130 && hi - lo < 130) letter[size_t(y) * size_t(img.w) + size_t(x)] = 1;
    }
  }
  for (int y = 0; y < img.h; ++y) {
    for (int x = 0; x < img.w; ++x) {
      for (int j = -2; j <= 2 && !mask[size_t(y) * size_t(img.w) + size_t(x)]; ++j) {
        for (int i = -2; i <= 2; ++i) {
          const int sx = x + i, sy = y + j;
          if (sx >= 0 && sy >= 0 && sx < img.w && sy < img.h &&
              letter[size_t(sy) * size_t(img.w) + size_t(sx)]) {
            mask[size_t(y) * size_t(img.w) + size_t(x)] = 1;
            break;
          }
        }
      }
    }
  }
  for (int pass = 0; pass < 64; ++pass) {
    std::vector<std::pair<size_t, std::array<uint8_t, 4>>> filled;
    for (int y = 0; y < img.h; ++y) {
      for (int x = 0; x < img.w; ++x) {
        if (!mask[size_t(y) * size_t(img.w) + size_t(x)]) continue;
        int acc[4] = {}, n = 0;
        for (int j = -1; j <= 1; ++j) {
          for (int i = -1; i <= 1; ++i) {
            const int sx = x + i, sy = y + j;
            if ((i || j) && sx >= 0 && sy >= 0 && sx < img.w && sy < img.h &&
                !mask[size_t(sy) * size_t(img.w) + size_t(sx)]) {
              for (int c = 0; c < 4; ++c) acc[c] += img.at(sx, sy)[c];
              ++n;
            }
          }
        }
        if (n) {
          filled.push_back({size_t(y) * size_t(img.w) + size_t(x),
                            {uint8_t(acc[0] / n), uint8_t(acc[1] / n), uint8_t(acc[2] / n),
                             uint8_t(acc[3] / n)}});
        }
      }
    }
    if (filled.empty()) break;
    for (const auto& [i, c] : filled) {
      std::memcpy(&img.px[i * 4], c.data(), 4);
      mask[i] = 0;
    }
  }
}

// What a prompt shows: a button, or a stick's or the d-pad's four directions.
enum Glyph { kGA, kGB, kGX, kGY, kGLB, kGRB, kGLT, kGRT, kGStart, kGBack, kGLMove, kGRMove, kGDpad };
constexpr const char* kGlyphFlags[] = {
    "keybind_a", "keybind_b", "keybind_x", "keybind_y", "keybind_left_shoulder",
    "keybind_right_shoulder", "keybind_left_trigger", "keybind_right_trigger", "keybind_start",
    "keybind_back"};
// Up, left, down, right.
constexpr const char* kMoveFlags[3][4] = {
    {"keybind_lstick_up", "keybind_lstick_left", "keybind_lstick_down", "keybind_lstick_right"},
    {"keybind_rstick_up", "keybind_rstick_left", "keybind_rstick_down", "keybind_rstick_right"},
    {"keybind_dpad_up", "keybind_dpad_left", "keybind_dpad_down", "keybind_dpad_right"}};

// kErase: the art kept, its letters painted out, the key drawn in the rect;
// kCell: an atlas cell, cleared, the key drawn in it.
enum Style { kErase, kCell };
struct Region {
  Glyph glyph;
  Style style;
  uint16_t x0, y0, x1, y1;
};
struct PromptTexture {
  const char* package;
  std::string path;
  int width, height;
  std::vector<Region> regions;
  bool mash = false;  // a mash prompt's: the pc scheme mashes it with WASD
  // The timed press's (Synchronic): its white ring is what the shrinking
  // circle closes onto, so a bare key keeps it (only inside it is cleared).
  bool ring = false;
};

std::vector<PromptTexture> PromptTextures(bool ps3) {
  // QTE buttons by shape: the face (3D ellipse, 3D circle, flat circle), the
  // sticks, the tall and short triggers, the bumpers. The PS3 art's tall
  // triggers have their letters higher (R2 at the middle, not RT low).
  constexpr uint8_t e3d[4] = {42, 46, 86, 90}, c3d[4] = {42, 43, 86, 87};
  constexpr uint8_t flat[4] = {40, 40, 88, 88}, stick[4] = {40, 40, 90, 90};
  constexpr uint8_t tall_xenon[4] = {41, 64, 89, 112}, tall_ps3[4] = {38, 44, 91, 88};
  const uint8_t* tall = ps3 ? tall_ps3 : tall_xenon;
  constexpr uint8_t trig[4] = {45, 58, 85, 98};
  constexpr uint8_t bump[4] = {40, 44, 88, 80};
  struct Qte {
    const char* id;
    Glyph glyph;
    const uint8_t* r;
  };
  const Qte qte[] = {
      {"I11", kGY, e3d}, {"I14", kGA, e3d}, {"I16", kGB, e3d}, {"I18", kGX, e3d},
      {"I1A", kGY, e3d}, {"IB", kGA, e3d}, {"ID", kGB, e3d}, {"IF", kGX, e3d},
      {"I2", kGA, c3d}, {"I4", kGB, c3d}, {"I6", kGX, c3d}, {"I8", kGY, c3d},
      {"I68", kGA, flat}, {"I6B", kGB, flat}, {"I6E", kGX, flat}, {"I71", kGY, flat},
      {"I75", kGA, flat}, {"I78", kGB, flat}, {"I7B", kGX, flat}, {"I7E", kGY, flat},
      {"I34", kGLMove, stick}, {"I36", kGRMove, stick}, {"I39", kGLMove, stick},
      {"I3B", kGRMove, stick}, {"I22", kGRT, tall}, {"I26", kGRT, tall}, {"I2C", kGRT, tall},
      {"I50", kGLT, trig}, {"I56", kGRT, trig}, {"I5D", kGLT, trig}, {"I63", kGRT, trig},
      {"I4D", kGLB, bump}, {"I53", kGRB, bump}, {"I5A", kGLB, bump}, {"I60", kGRB, bump},
  };
  std::vector<PromptTexture> out;
  for (const Qte& q : qte) {
    out.push_back({"Startup.xxx", std::string("ButtonsXenon.Buttons_") + q.id, 128, 128,
                   {{q.glyph, kErase, q.r[0], q.r[1], q.r[2], q.r[3]}}});
    // The mash prompts' own art (mc_Button_Barrage: the 3D buttons).
    out.back().mash = q.r == e3d || q.r == c3d;
  }
  out.push_back({"Startup.xxx", "ButtonsXenon.Synchronic.Button", 128, 128, {{kGY, kErase, 36, 36, 92, 92}}});
  out.back().ring = true;
  out.push_back({"Startup.xxx", "ButtonsXenon.Gauge.UnlimitedButton", 64, 32, {{kGLT, kErase, 17, 4, 47, 30}}});
  // The help bar: A B X Y LB RB LT RT / LS RS pad START BACK.
  PromptTexture common{"BCGame.xxx", "Common.Common_I61", 256, 128, {}};
  const Glyph row0[] = {kGA, kGB, kGX, kGY, kGLB, kGRB, kGLT, kGRT};
  const Glyph row1[] = {kGLMove, kGRMove, kGDpad, kGStart, kGBack};
  for (int c = 0; c < 8; ++c) common.regions.push_back({row0[c], kCell, uint16_t(c * 32), 0, uint16_t(c * 32 + 32), 32});
  for (int c = 0; c < 5; ++c) common.regions.push_back({row1[c], kCell, uint16_t(c * 32), 32, uint16_t(c * 32 + 32), 64});
  out.push_back(std::move(common));
  out.push_back({"Huds_SF.xxx", "Huds.Huds_I67", 128, 64, {{kGLB, kCell, 0, 4, 58, 28}}});
  return out;
}

// The key of a bind ("E,I": the first; "Shift+W": W).
std::string KeyOf(const std::string& bind) {
  std::string key = bind.substr(0, bind.find(','));
  if (const size_t plus = key.rfind('+'); plus != std::string::npos && plus + 1 < key.size()) {
    key = key.substr(plus + 1);
  }
  while (!key.empty() && key.back() == ' ') key.pop_back();
  while (!key.empty() && key.front() == ' ') key.erase(key.begin());
  return key;
}

// What the keys are drawn from: one name per glyph ("" none), or four for the
// directions; "Mouse" for the mouse as the right stick.
// The keys come from the control scheme in play (input/control_scheme.h):
// the pc one's QTE binds on the QTE prompts, its fights' on the others (its
// rail shooters' there).
std::string BindsSignature() {
  using asura::input::Section;
  std::string s = rex::cvar::GetFlagByName("mnk_mouse") + ";" + rex::cvar::GetFlagByName("mnk_scheme") + ";" +
                  rex::cvar::GetFlagByName("mnk_qte_mash") + ";" + rex::cvar::GetFlagByName("mnk_qte_rotate") + ";";
  for (const Section section : {Section::kFight, Section::kRail, Section::kQte}) {
    for (const char* f : kGlyphFlags) s += KeyOf(asura::input::PromptKeys(f, section)) + ";";
    for (const auto& dirs : kMoveFlags) {
      for (const char* f : dirs) s += KeyOf(asura::input::PromptKeys(f, section)) + ";";
    }
  }
  return s;
}

// A QTE's prompt (the Buttons movie's, Synchronic's), not the HUD's or the
// help bar's.
bool QteTexture(const PromptTexture& spec) {
  return spec.path.rfind("ButtonsXenon.", 0) == 0 && spec.path != "ButtonsXenon.Gauge.UnlimitedButton";
}

// The stick that a rotation prompt shows (mc_Stick_Rotate: the left and
// right sticks' first art; the direction prompts' too).
bool RotateTexture(const PromptTexture& spec) {
  return spec.path == "ButtonsXenon.Buttons_I34" || spec.path == "ButtonsXenon.Buttons_I36";
}

class KeyArt {
 public:
  explicit KeyArt(fs::path folder) : folder_(std::move(folder)) {}
  // A key's art, trimmed; null when there is none.
  const Rgba* Get(const std::string& key) {
    if (key.empty()) return nullptr;
    auto [it, inserted] = cache_.try_emplace(key);
    if (inserted) {
      Rgba img;
      img.px = LoadImage(folder_ / (key + ".png"), img.w, img.h);
      if (!img.px.empty()) it->second = Trim(img);
    }
    return it->second.px.empty() ? nullptr : &it->second;
  }

 private:
  fs::path folder_;
  std::map<std::string, Rgba> cache_;
};

// `key` scaled to fit the rect, centred, over its shadow.
void DrawKey(Rgba& img, const Rgba& key, int x0, int y0, int x1, int y1, bool shadow) {
  const int bw = x1 - x0, bh = y1 - y0;
  const double s = std::min(double(bw) / key.w, double(bh) / key.h);
  const Rgba k = Resize(key, int(key.w * s + 0.5), int(key.h * s + 0.5));
  const int ox = x0 + (bw - k.w) / 2, oy = y0 + (bh - k.h) / 2;
  if (shadow) Over(img, Shadow(k), ox, oy + 1);
  Over(img, k, ox, oy);
}

// Clears the button inside a round prompt's ring, keeping the ring: around
// the art's centre, the radius where it's brightest (the white ring), the
// inside up to a little before it faded out.
void ClearInsideRing(Rgba& img) {
  double sx = 0, sy = 0, n = 0;
  for (int y = 0; y < img.h; ++y) {
    for (int x = 0; x < img.w; ++x) {
      if (img.at(x, y)[3] > 128) sx += x, sy += y, n += 1;
    }
  }
  if (!n) return;
  const double cx = sx / n, cy = sy / n;
  const int max_r = std::min(img.w, img.h) / 2;
  std::vector<double> bright(size_t(max_r) + 1, 0.0), count(size_t(max_r) + 1, 0.0);
  for (int y = 0; y < img.h; ++y) {
    for (int x = 0; x < img.w; ++x) {
      const int d = int(std::hypot(x - cx, y - cy) + 0.5);
      if (d > max_r) continue;
      const uint8_t* p = img.at(x, y);
      bright[size_t(d)] += (p[0] + p[1] + p[2]) / 3.0 * p[3] / 255.0;
      count[size_t(d)] += 1;
    }
  }
  int ring = 0;
  for (int d = max_r / 4; d <= max_r; ++d) {
    if (count[size_t(d)] && bright[size_t(d)] / count[size_t(d)] >
                                (ring ? bright[size_t(ring)] / count[size_t(ring)] : 0.0)) {
      ring = d;
    }
  }
  if (!ring) return;
  const double edge = ring - 2.5;  // the ring's inner half, faded over a pixel
  for (int y = 0; y < img.h; ++y) {
    for (int x = 0; x < img.w; ++x) {
      const double keep = std::clamp(std::hypot(x - cx, y - cy) - edge, 0.0, 1.0);
      uint8_t* p = img.at(x, y);
      if (keep <= 0.0) {
        std::memset(p, 0, 4);
      } else if (keep < 1.0) {
        p[3] = uint8_t(p[3] * keep + 0.5);
      }
    }
  }
}

// Draws the glyph in the rect; false when a key has no art (left as it is).
// `menu`: the help bar on a menu with the mouse (A the left button, B the right).
// `spin`: a stick's rotation turned by the mouse (the mouse drawn for either
// stick). `bare`: the key alone, the pad's button art cleared (not the letters
// erased from it); `ring`: but the ring around it kept (ClearInsideRing).
bool DrawGlyph(Rgba& img, const Region& r, KeyArt& art, bool mouse, asura::input::Section section,
               bool menu = false, bool spin = false, bool bare = false, bool ring = false) {
  // The help bar's keys as drawn (their own transparency); QTE ones keep an
  // edge on the bright, glowing buttons.
  const bool shadow = r.style == kErase;
  const int x0 = r.x0, y0 = r.y0, x1 = r.x1, y1 = r.y1;
  const int inset = r.style == kCell ? 1 : 0;
  if (r.glyph <= kGBack) {
    const Rgba* key = menu && r.glyph == kGA   ? art.Get("LMB")
                      : menu && r.glyph == kGB ? art.Get("RMB")
                                               : art.Get(KeyOf(asura::input::PromptKeys(kGlyphFlags[r.glyph], section)));
    if (!key) return false;
    if (bare && ring) {
      ClearInsideRing(img);
    } else if (bare) {
      std::fill(img.px.begin(), img.px.end(), uint8_t(0));
    } else if (r.style == kErase) {
      EraseLetters(img, x0, y0, x1, y1);
    }
    if (r.style == kCell) {
      for (int y = y0; y < y1; ++y) std::memset(img.at(x0, y), 0, size_t(x1 - x0) * 4);
    }
    DrawKey(img, *key, x0 + inset, y0 + inset, x1 - inset, y1 - inset, shadow);
    return true;
  }
  const int set = r.glyph == kGLMove ? 0 : r.glyph == kGRMove ? 1 : 2;
  const Rgba* keys[4] = {};
  const Rgba* whole = (set == 1 || (spin && set == 0)) && mouse ? art.Get("Mouse") : nullptr;
  if (!whole) {
    for (int i = 0; i < 4; ++i) {
      keys[i] = art.Get(KeyOf(asura::input::PromptKeys(kMoveFlags[set][i], section)));
      if (!keys[i]) return false;
    }
  }
  if (bare) {
    std::fill(img.px.begin(), img.px.end(), uint8_t(0));
  } else if (r.style == kErase) {
    EraseLetters(img, x0, y0, x1, y1);
  }
  if (r.style == kCell) {
    for (int y = y0; y < y1; ++y) std::memset(img.at(x0, y), 0, size_t(x1 - x0) * 4);
  }
  if (whole) {
    DrawKey(img, *whole, x0 + inset, y0 + inset, x1 - inset, y1 - inset, shadow);
    return true;
  }
  // Up above left, down, right: three keys across, two rows.
  const int w = x1 - x0 - 2 * inset, h = y1 - y0 - 2 * inset;
  const int cell = std::min(w / 3, h / 2);
  const int left = x0 + inset + (w - cell * 3) / 2, top = y0 + inset + (h - cell * 2) / 2;
  const int at[4][2] = {{1, 0}, {0, 1}, {1, 1}, {2, 1}};
  for (int i = 0; i < 4; ++i) {
    const int cx = left + at[i][0] * cell, cy = top + at[i][1] * cell;
    DrawKey(img, *keys[i], cx, cy, cx + cell, cy + cell, shadow);
  }
  return true;
}

// As the renderer's (mantra_renderer/texture_swap.h).
struct MantraTextureSwap {
  const uint8_t* original;
  const uint8_t* replacement;
  uint32_t size, width, height;
};
using SetSwaps = void (*)(const MantraTextureSwap*, int);
using EnableSwaps = void (*)(int);

// The prompt textures as the game reads them (mip 0), loaded once.
struct Original {
  const PromptTexture* spec;
  std::vector<uint8_t> mip;
};

struct KeyboardPrompts {
  std::mutex mutex;  // one build at a time (and the sets below)
  std::vector<PromptTexture> specs;
  std::vector<Original> originals;
  std::string built_for;  // BindsSignature of the set given
  // The set built: each texture drawn and its keys; the help bar's for a
  // menu with the mouse (KeyboardPromptsOnMenu), when there is one.
  std::vector<const Original*> which;
  std::vector<std::vector<uint8_t>> replacements;
  int help_bar = -1;
  std::vector<uint8_t> help_bar_menu;
  std::atomic<bool> on_menu{false};
  bool sent_menu = false;
  // The QTE prompts drawn with the fights' keys, for a fight's prompts
  // (KeyboardPromptsOnCounter); by `which`, empty for the others.
  std::vector<std::vector<uint8_t>> counter;
  std::atomic<bool> on_counter{false};
  bool sent_counter = false;
  // The HUD and help bar drawn with the rail shooters' keys
  // (KeyboardPromptsOnRail); by `which`, empty where they are the same.
  std::vector<std::vector<uint8_t>> rail;
  std::atomic<bool> on_rail{false};
  bool sent_rail = false;
  // The sticks' QTE prompts drawn with the mouse, for a rotation the mouse
  // turns (KeyboardPromptsOnRotate); by `which`, empty for the others.
  std::vector<std::vector<uint8_t>> rotate;
  std::atomic<bool> on_rotate{false};
  bool sent_rotate = false;
  fs::path game_data, ps3_folder, art_folder;
  bool loaded = false;
  SetSwaps set = nullptr;
  EnableSwaps enable = nullptr;
};
KeyboardPrompts g_keys;

bool LoadOriginals(KeyboardPrompts& k) {
  k.specs = PromptTextures(!k.ps3_folder.empty());
  std::map<std::string, std::vector<uint8_t>> bodies;
  for (const PromptTexture& spec : k.specs) {
    auto [it, inserted] = bodies.try_emplace(spec.package);
    if (!inserted) continue;
    // The PS3 copy when the game reads it (button_prompts_ps3: written
    // uncompressed, as it is).
    std::error_code ec;
    const fs::path ps3 = k.ps3_folder.empty() ? fs::path() : k.ps3_folder / spec.package;
    std::string error;
    if (!ps3.empty() && fs::is_regular_file(ps3, ec)) {
      std::ifstream in(ps3, std::ios::binary);
      it->second.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      if (!it->second.empty()) continue;
      REXLOG_WARN("Keyboard prompts: can't read {}", ps3.string());
    }
    if (!UnpackPackage(k.game_data / kCooked / spec.package, it->second, &error)) {
      REXLOG_WARN("Keyboard prompts: can't read {} ({})", spec.package, error);
      it->second.clear();
    }
  }
  for (auto& [name, body] : bodies) {
    if (body.empty()) continue;
    Package package(body);
    if (!package.Parse()) continue;
    for (const auto& e : package.exports()) {
      if (package.ClassName(e) != "Texture2D") continue;
      const std::string path = package.Path(e);
      for (const PromptTexture& spec : k.specs) {
        if (name != spec.package || path != spec.path) continue;
        Package::Texture t;
        const uint32_t wb = uint32_t(spec.width + 3) / 4, hb = uint32_t(spec.height + 3) / 4;
        const size_t size = size_t((wb + 31) & ~31u) * ((hb + 31) & ~31u) * 16;
        if (!package.ReadTexture(e, t) || t.format != "PF_DXT5" || t.width != spec.width ||
            t.height != spec.height || t.mip_size < size) {
          REXLOG_WARN("Keyboard prompts: {} isn't the texture expected; skipped", path);
          continue;
        }
        k.originals.push_back({&spec, std::vector<uint8_t>(&body[t.mip_at], &body[t.mip_at] + size)});
      }
    }
  }
  return !k.originals.empty();
}

// The help bar's atlas (in menus, and in the HUD's dialogs).
bool HelpBarTexture(const PromptTexture& spec) { return spec.path == "Common.Common_I61"; }

// Gives the set built to the renderer, the help bar's as the menu wants.
// With g_keys.mutex held.
void SendKeyboardPrompts() {
  const bool menu = g_keys.on_menu.load() && !g_keys.help_bar_menu.empty();
  const bool counter = g_keys.on_counter.load();
  const bool rail = g_keys.on_rail.load();
  const bool rotate = g_keys.on_rotate.load();
  std::vector<MantraTextureSwap> swaps;
  for (size_t i = 0; i < g_keys.which.size(); ++i) {
    const uint8_t* keys = menu && int(i) == g_keys.help_bar ? g_keys.help_bar_menu.data()
                          : rotate && i < g_keys.rotate.size() && !g_keys.rotate[i].empty()
                              ? g_keys.rotate[i].data()
                          : counter && i < g_keys.counter.size() && !g_keys.counter[i].empty()
                              ? g_keys.counter[i].data()
                          : rail && i < g_keys.rail.size() && !g_keys.rail[i].empty()
                              ? g_keys.rail[i].data()
                              : g_keys.replacements[i].data();
    swaps.push_back({g_keys.which[i]->mip.data(), keys, uint32_t(g_keys.which[i]->mip.size()),
                     uint32_t(g_keys.which[i]->spec->width), uint32_t(g_keys.which[i]->spec->height)});
  }
  g_keys.set(swaps.data(), int(swaps.size()));
  g_keys.sent_menu = menu;
  g_keys.sent_counter = counter;
  g_keys.sent_rail = rail;
  g_keys.sent_rotate = rotate;
}

// Draws the keys for the binds now and gives the set to the renderer.
void BuildKeyboardPrompts() {
  std::lock_guard lock(g_keys.mutex);
  const auto start = std::chrono::steady_clock::now();
  if (!g_keys.loaded) {
    g_keys.loaded = true;
    if (!LoadOriginals(g_keys)) {
      REXLOG_WARN("Keyboard prompts: none of the prompt textures found");
      return;
    }
  }
  if (g_keys.originals.empty()) return;
  const std::string signature = BindsSignature();
  if (signature == g_keys.built_for) return;
  const bool mouse = rex::cvar::GetFlagByName("mnk_mouse") == "true";
  KeyArt art(g_keys.art_folder);
  std::vector<std::vector<uint8_t>> replacements;
  std::vector<const Original*> which;
  int help_bar = -1;
  std::vector<uint8_t> help_bar_menu;
  std::vector<std::vector<uint8_t>> counter, rail, rotate;
  using asura::input::Section;
#ifndef __ANDROID__
  const bool pc = &asura::input::ActiveScheme() == &asura::input::PcScheme();
#else
  const bool pc = false;
#endif
  // The pc scheme's QTE choices (input/keyboard_mouse.cpp).
  const bool mash_wasd = pc && rex::cvar::GetFlagByName("mnk_qte_mash") != "button";
  const bool spin_mouse = pc && rex::cvar::GetFlagByName("mnk_qte_rotate") == "mouse";
  // `keys`: the play whose keys are drawn (a QTE prompt's, by default the
  // QTEs'); `spin`: a stick's rotation by the mouse.
  const auto draw = [&](const Original& o, bool menu, std::vector<uint8_t>* out,
                        Section keys = Section::kQte, bool spin = false) {
    const PromptTexture& spec = *o.spec;
    Rgba img = DecodeDxt5(o.mip.data(), spec.width, spec.height);
    bool drawn = false;
    const Section section = QteTexture(spec) ? keys : keys == Section::kQte ? Section::kFight : keys;
    for (Region r : spec.regions) {
      // A QTE's button: the key alone, without the pad's button behind it
      // (the sticks' keep their art). Desktop only.
#ifndef __ANDROID__
      const bool bare = QteTexture(spec) && r.glyph <= kGBack;
#else
      const bool bare = false;
#endif
      if (spec.mash && mash_wasd) r.glyph = kGLMove;  // mashed with WASD (input/keyboard_mouse.cpp)
      drawn |= DrawGlyph(img, r, art, mouse, section, menu, spin, bare, spec.ring);
    }
    if (!drawn) return false;
    *out = o.mip;
    return WriteDxt5(img.px.data(), img.w, img.h, spec.width, spec.height, out->data(), out->size());
  };
  for (const Original& o : g_keys.originals) {
    std::vector<uint8_t> mip;
    if (!draw(o, false, &mip)) continue;
    if (mouse && HelpBarTexture(*o.spec) && draw(o, true, &help_bar_menu)) {
      help_bar = int(which.size());
    }
    std::vector<uint8_t> fight, shooter, spin;
#ifndef __ANDROID__  // fights' prompts (game/qte_prompt_style.h), rail shooters': desktop only
    if (spin_mouse && RotateTexture(*o.spec) && (!draw(o, false, &spin, Section::kQte, true) || spin == mip)) {
      spin.clear();
    }
    if (QteTexture(*o.spec) && (!draw(o, false, &fight, Section::kFight) || fight == mip)) fight.clear();
    if (!QteTexture(*o.spec) && (!draw(o, false, &shooter, Section::kRail) || shooter == mip)) {
      shooter.clear();
    }
#endif
    counter.push_back(std::move(fight));
    rail.push_back(std::move(shooter));
    rotate.push_back(std::move(spin));
    replacements.push_back(std::move(mip));
    which.push_back(&o);
  }
  g_keys.which = std::move(which);
  g_keys.replacements = std::move(replacements);
  g_keys.counter = std::move(counter);
  g_keys.rail = std::move(rail);
  g_keys.rotate = std::move(rotate);
  g_keys.help_bar = help_bar;
  g_keys.help_bar_menu = help_bar < 0 ? std::vector<uint8_t>() : std::move(help_bar_menu);
  SendKeyboardPrompts();
  g_keys.built_for = signature;
  REXLOG_INFO("Keyboard prompts: {} of {} textures drawn ({} ms)", g_keys.which.size(),
              g_keys.originals.size(),
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start)
                  .count());
}

void OnInputDevice(asura::input::InputDevice device) {
  if (g_keys.enable) g_keys.enable(device == asura::input::InputDevice::kKeyboard);
}

}  // namespace

void StartKeyboardPrompts(rex::Runtime* runtime, uint32_t prompts) {
  if (!runtime || g_keys.set) return;
  g_keys.set = reinterpret_cast<SetSwaps>(
      platform::LoadedLibrarySymbol("rexgpu-mantra", "mantra_set_texture_swaps"));
  g_keys.enable = reinterpret_cast<EnableSwaps>(
      platform::LoadedLibrarySymbol("rexgpu-mantra", "mantra_enable_texture_swaps"));
  if (!g_keys.set || !g_keys.enable) {
    g_keys.set = nullptr;
    REXLOG_INFO("Keyboard prompts: the renderer can't swap textures; prompts stay the pad's");
    return;
  }
  g_keys.game_data = runtime->game_data_root();
  const fs::path cache = asura::ui::GameCacheRoot();
  if (prompts == kButtonsPs3 && !cache.empty()) g_keys.ps3_folder = cache / "button_prompts_ps3";
  const fs::path exe = asura::platform::ExePath();
  g_keys.art_folder = exe.empty() ? fs::path() : exe.parent_path() / "assets" / "buttons" / "keyboard";
  asura::input::SetInputDeviceListener(OnInputDevice);
  OnInputDevice(asura::input::LastInputDevice());
  std::thread(BuildKeyboardPrompts).detach();
}

void RefreshKeyboardPrompts() {
  if (!g_keys.set) return;
  std::thread(BuildKeyboardPrompts).detach();
}

void KeyboardPromptsOnCounter(bool counter) {
  if (g_keys.on_counter.exchange(counter) == counter || !g_keys.set) return;
  std::thread([] {
    std::lock_guard lock(g_keys.mutex);
    if (g_keys.which.empty()) return;
    if (g_keys.sent_counter != g_keys.on_counter.load()) SendKeyboardPrompts();
  }).detach();
}

void KeyboardPromptsOnRotate(bool rotate) {
  if (g_keys.on_rotate.exchange(rotate) == rotate || !g_keys.set) return;
  std::thread([] {
    std::lock_guard lock(g_keys.mutex);
    if (g_keys.which.empty()) return;
    if (g_keys.sent_rotate != g_keys.on_rotate.load()) SendKeyboardPrompts();
  }).detach();
}

void KeyboardPromptsOnRail(bool rail) {
  if (g_keys.on_rail.exchange(rail) == rail || !g_keys.set) return;
  std::thread([] {
    std::lock_guard lock(g_keys.mutex);
    if (g_keys.which.empty()) return;
    if (g_keys.sent_rail != g_keys.on_rail.load()) SendKeyboardPrompts();
  }).detach();
}

void KeyboardPromptsOnMenu(bool menu) {
  if (g_keys.on_menu.exchange(menu) == menu || !g_keys.set) return;
  std::thread([] {
    std::lock_guard lock(g_keys.mutex);
    if (g_keys.which.empty() || g_keys.help_bar_menu.empty()) return;
    if (g_keys.sent_menu != g_keys.on_menu.load()) SendKeyboardPrompts();
  }).detach();
}

}  // namespace asura::game
