// Widescreen Scaleform (scaleform_layout.h).
//
// Scaleform GFx 3.x, linked into the game (found in the image, ASURA_DUMP_IMAGE):
//   GFxMovieRoot (vtable 0x82028C10): +36 its levels ({level, root sprite},
//     8 bytes each), +40 their count; +64 its GViewport (52 bytes: buffer
//     width, height, left, top, width, height, scissor x4, scale +40, a
//     pixel's aspect +44, flags +48); +136 the scale mode (0 no scale, 1 show
//     all, 2 exact fit, 3 no border); +140 alignment; +144..+156 the visible
//     stage (left, top, right, bottom; twips), from UpdateViewport sub_82A775F0.
//     Slot +100 SetViewport sub_82A81BD0; Display sub_82A7BD88 (the
//     renderer's BeginDisplay, each level's sprite drawn, EndDisplay).
//   GFxCharacter: +0 vtable (+52 GetBounds(out rect, this, matrix)), +20
//     depth, +32 parent, +68 matrix (sx shx tx / shy sy ty, twips).
//   GFxSprite: +196 its display list (+0 GFxCharacter**, +4 count).
//
// The game gives every movie a 1280x720 viewport, exact fit.
//
// Debug: ASURA_GFX_LOG=1 logs each movie's viewport and, now and then, its
// top-level elements as laid out.
#include "scaleform_layout.h"
#include "cutscene_bars.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/xmemory.h>

namespace asura::game {
namespace {

constexpr float kStageW = 1280.0f, kStageH = 720.0f;
constexpr float kTwips = 20.0f;
// Elements this near a side of the stage (and within its half) belong to it.
constexpr float kEdgeZone = 0.3f;
// An element that moved within this many of its movie's frames follows the 3D.
constexpr uint32_t kMovingFrames = 45;

std::atomic<rex::memory::Memory*> g_memory{nullptr};
std::atomic<float> g_pixel_aspect{1.0f};
std::atomic<float> g_area{16.0f / 9.0f};
std::atomic<int> g_eyecatch_sides{0};  // SetEyecatchSides
std::atomic<void (*)(double)> g_show_framed{nullptr};

bool Readable(uint32_t address, uint32_t size) {
  rex::memory::Memory* memory = g_memory.load(std::memory_order_relaxed);
  if (!memory || address < 0x10000 || address + size < address) return false;
  auto* heap = memory->LookupHeap(address);
  return heap && heap->QueryRangeAccess(address, address + size - 1) !=
                     rex::memory::PageAccess::kNoAccess;
}

uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

float LoadF(uint8_t* base, uint32_t address) {
  const uint32_t v = Load32(base, address);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, 4);
}

void StoreF(uint8_t* base, uint32_t address, float value) {
  uint32_t v;
  std::memcpy(&v, &value, 4);
  Store32(base, address, v);
}

bool LogEnabled() {
  static const bool on = [] {
    const char* v = std::getenv("ASURA_GFX_LOG");
    return v && *v && *v != '0';
  }();
  return on;
}

// A guest C string of printable text at `address`, or "".
std::string GuestText(uint8_t* base, uint32_t address) {
  std::string s;
  for (uint32_t i = 0; i < 96; ++i) {
    if (!Readable(address + i, 1)) return {};
    const char c = char(base[address + i]);
    if (!c) break;
    if (uint8_t(c) < 32 || uint8_t(c) > 126) return {};
    s += c;
  }
  return s;
}

// The movie's name ("MovieView \"Huds\"": the renderer's label), searched
// within a few pointers of its root sprite (the path varies), for the log.
std::string MovieName(uint8_t* base, uint32_t object, int levels) {
  if (!Readable(object, 256)) return {};
  for (uint32_t off = 0; off < 256; off += 4) {
    const uint32_t p = Load32(base, object + off);
    if (!Readable(p, 16)) continue;
    std::string text = GuestText(base, p);
    if (text.rfind("MovieView", 0) == 0) return text.substr(std::min<size_t>(text.size(), 10));
    if (levels > 1 && p != object) {
      text = MovieName(base, p, levels - 1);
      if (!text.empty()) return text;
    }
  }
  return {};
}

// The movies whose viewport was changed here (to put back when widescreen
// goes off).
uint32_t g_changed_roots[64] = {};

bool Changed(uint32_t root) {
  for (uint32_t r : g_changed_roots) {
    if (r == root) return true;
  }
  return false;
}

void MarkChanged(uint32_t root, bool changed) {
  for (uint32_t& r : g_changed_roots) {
    if (r == root) {
      if (!changed) r = 0;
      return;
    }
  }
  if (!changed) return;
  for (uint32_t& r : g_changed_roots) {
    if (!r) {
      r = root;
      return;
    }
  }
}

// A viewport (52 bytes at `vp`, about to be the movie `root`'s) made to show
// the stage undistorted on stretched guest pixels.
void AdjustViewport(uint8_t* base, uint32_t root, uint32_t vp) {
  const float aspect = g_pixel_aspect.load(std::memory_order_relaxed);
  const bool full = Load32(base, vp) == 1280 && Load32(base, vp + 4) == 720 &&
                    Load32(base, vp + 16) == 1280 && Load32(base, vp + 20) == 720;
  if (!full) return;
  const uint32_t mode = Load32(base, root + 136);
  if (aspect != 1.0f) {
    StoreF(base, vp + 44, aspect);
    if (mode == 2) Store32(base, root + 136, 1);  // exact fit: show all
    MarkChanged(root, true);
  } else if (Changed(root)) {
    StoreF(base, vp + 44, 1.0f);
    if (mode == 1) Store32(base, root + 136, 2);
    MarkChanged(root, false);
  }
}

// An element's bounds in its parent's space (twips), by its own GetBounds.
bool Bounds(PPCContext& ctx, uint8_t* base, uint32_t ch, float out[4]) {
  const uint32_t vtable = Load32(base, ch);
  if (!Readable(vtable + 52, 4)) return false;
  const uint32_t fn = Load32(base, vtable + 52);
  PPCFunc* f = rex::runtime::ResolveIndirectFunction(fn);
  if (!f) return false;
  const PPCContext saved = ctx;
  const uint32_t rect = (ctx.r1.u32 - 64) & ~15u;
  ctx.r1.u64 = rect - 512;
  ctx.r3.u64 = rect;
  ctx.r4.u64 = ch;
  ctx.r5.u64 = ch + 68;
  f(ctx, base);
  for (int i = 0; i < 4; ++i) out[i] = LoadF(base, rect + 4 * i);
  ctx = saved;
  return std::isfinite(out[0]) && std::isfinite(out[2]) && out[2] > out[0] &&
         std::isfinite(out[1]) && std::isfinite(out[3]) && out[3] > out[1];
}

// Elements seen, by address: where they were, to tell what moves.
struct Seen {
  uint32_t ch = 0;
  float tx = 0.0f, ty = 0.0f;
  uint32_t moved = 0;  // its movie's frame it last moved in (0: never)
};
Seen g_seen[2048];

Seen& Find(uint32_t ch, bool* fresh) {
  uint32_t i = (ch >> 2) * 2654435761u % std::size(g_seen);
  for (uint32_t n = 0; n < 8; ++n, i = (i + 1) % std::size(g_seen)) {
    if (g_seen[i].ch == ch) {
      *fresh = false;
      return g_seen[i];
    }
    if (!g_seen[i].ch) break;
  }
  *fresh = true;
  g_seen[i] = {};
  g_seen[i].ch = ch;
  return g_seen[i];
}

// Per movie: its frames drawn, for telling what moves.
struct Movie {
  uint32_t root = 0;
  uint32_t frame = 0;
  std::string name;
  // The HUD over the 3D: what moves in it follows the 3D (lock-on marks,
  // reticles), and its containers across the screen (at the stage's origin)
  // hold pieces of their own (marks, tips) laid out one by one.
  bool hud = false;
  // Drawn on black, its whole visible stage (an eyecatch's art: the 3D
  // behind it is no part of it).
  bool framed = false;  // its sides blurred (mantra_show_framed)
  bool black = false;
};

// Movies (by name) of the HUD over the 3D.
bool HudMovie(const std::string& name) {
  return name.rfind("Huds", 0) == 0 || name == "Advertise";
}
Movie g_movies[64];
uint32_t g_movie_next = 0;

Movie& FindMovie(uint8_t* base, uint32_t root, uint32_t sprite) {
  for (Movie& m : g_movies) {
    if (m.root == root) return m;
  }
  Movie& m = g_movies[g_movie_next++ % std::size(g_movies)];
  m = {};
  m.root = root;
  m.name = MovieName(base, sprite, 4);
  m.name.erase(std::remove(m.name.begin(), m.name.end(), '"'), m.name.end());
  m.hud = HudMovie(m.name);
  m.black = m.name == "EyeCatch";
  // A picture across the stage under its text: its sides blurred from it.
  m.framed = m.black || m.name == "Result" || m.name == "ToBeContinued";
  return m;
}

// Where each element moved for this draw, to put back after it.
struct Moved {
  uint32_t ch;
  float m[6];  // its matrix: sx, shx, tx, shy, sy, ty (+68..+88)
};

Moved Keep(uint8_t* base, uint32_t ch) {
  Moved k{ch, {}};
  for (int i = 0; i < 6; ++i) k.m[i] = LoadF(base, ch + 68 + i * 4);
  return k;
}

const char* const kKinds[] = {"middle", "left", "right", "top", "bottom", "follows 3D", "spans"};

struct Frame {
  float extra_x, extra_y;    // the stage shown beyond each side (stage pixels)
  float area_x, area_y;      // ...within the HUD area
  float follow_x, follow_y;  // the whole screen over the stage, for what follows the 3D
  uint32_t frame;
  bool hud, log;
  bool markers;  // the Huds movie: its markers on the 3D known by depth
  bool qte;      // the Synchronic movie (button prompts)
  bool dying;    // the Dying movie
  bool prompts;  // the Buttons movie (QTE prompts)
};

// The Huds movie's elements the game puts on the 3D (BCGFxUI_Hud.UpdateMarker,
// UpdateTimeGauge, UpdateBurstTarget: a point projected on the 1280x720
// canvas, already across the whole wide view, set as the element's origin),
// by depth: mcInst_TargetMarker, mcInst_AimMarker, mcInst_OverheatGauge,
// mcInst_BurstTarget. mcInst_LockonMarker (35) stays at 0,0: its lock-on
// marks (attached, one per target) are placed in it.
bool TrackedDepth(uint32_t depth) {
  return depth == 1 || depth == 37 || depth == 129 || depth == 149;
}
constexpr uint32_t kLockonDepth = 35;

// The Buttons movie's prompts (BCGFxMovieButton: each an mc_ButtonBase
// attached in mcInst_Main, depth 1, its _x/_y set by SetPos to its target
// projected on the 1280x720 canvas every frame, or once to a 200/640/1080 x
// 200/360/520 grid) are tracked one by one, like the lock-on marks.
constexpr uint32_t kPromptsDepth = 1;

// An element whose origin is a projected point (at tx,ty in its parent, at
// ox,oy on the stage): its origin moved to where that point is on the wide
// screen, whatever it draws around it (animated rings, counters).
void Track(uint8_t* base, const Frame& f, uint32_t ch, float ox, float oy, Moved* moved,
           int capacity, int& count) {
  if (count >= capacity) return;
  const float tx = LoadF(base, ch + 76), ty = LoadF(base, ch + 88);
  const float x = tx / kTwips + ox, y = ty / kTwips + oy;
  const float dx = (x - kStageW * 0.5f) * (f.follow_x - 1.0f);
  const float dy = (y - kStageH * 0.5f) * (f.follow_y - 1.0f);
  if (dx == 0.0f && dy == 0.0f) return;
  moved[count++] = Keep(base, ch);
  StoreF(base, ch + 76, tx + dx * kTwips);
  StoreF(base, ch + 88, ty + dy * kTwips);
}

// Overlays drawn over the whole stage, stretched to the window's edges:
// Huds mcInst_Damage (164: blood strips along the 4 edges, on a hit), Dying's
// dark red tint (1) and Synchronic mcInst_Main's mcInst_Timing (1 in it: the
// white gradient flashed as a prompt's time runs).
bool Overlay(const Frame& f, int level, uint32_t depth) {
  return (f.markers && level == 0 && depth == 164) || (f.dying && level == 0 && depth == 1) ||
         (f.qte && level == 1 && depth == 1);
}

// Scales an element (at ox,oy on the stage: its parent's origin) about the
// stage's centre by the whole screen over the stage.
void Stretch(uint8_t* base, const Frame& f, uint32_t ch, float ox, float oy, Moved* moved,
             int capacity, int& count) {
  if (count >= capacity || (f.follow_x == 1.0f && f.follow_y == 1.0f)) return;
  moved[count++] = Keep(base, ch);
  const float s[2] = {f.follow_x, f.follow_y};
  const float c[2] = {kStageW * 0.5f - ox, kStageH * 0.5f - oy};  // in the parent
  for (int row = 0; row < 2; ++row) {
    const uint32_t m = ch + 68 + row * 12;  // x row: a, b, tx; y row: c, d, ty
    StoreF(base, m, LoadF(base, m) * s[row]);
    StoreF(base, m + 4, LoadF(base, m + 4) * s[row]);
    const float t = LoadF(base, m + 8) / kTwips;
    StoreF(base, m + 8, (c[row] + (t - c[row]) * s[row]) * kTwips);
  }
}

// The children of `sprite` (at ox,oy on the stage), each tracked.
void TrackChildren(uint8_t* base, const Frame& f, uint32_t sprite, float ox, float oy,
                   Moved* moved, int capacity, int& count) {
  if (!Readable(sprite, 204)) return;
  const uint32_t list = Load32(base, sprite + 196), n = Load32(base, sprite + 200);
  if (!n || n > 1024 || !Readable(list, n * 4)) return;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t ch = Load32(base, list + i * 4);
    if (!Readable(ch, 204) || Load32(base, ch + 32) != sprite) continue;
    Track(base, f, ch, ox, oy, moved, capacity, count);
  }
}

// Lays out the elements of `sprite`'s display list, whose space is the
// stage's moved by (ox, oy); fills `moved` with what to put back.
void LayoutList(PPCContext& ctx, uint8_t* base, const Frame& f, uint32_t sprite, float ox,
                float oy, int level, Moved* moved, int capacity, int& count) {
  if (!Readable(sprite, 204)) return;
  const uint32_t list = Load32(base, sprite + 196), n = Load32(base, sprite + 200);
  if (!n || n > 1024 || !Readable(list, n * 4)) return;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t ch = Load32(base, list + i * 4);
    if (!Readable(ch, 204) || Load32(base, ch + 32) != sprite) continue;
    const float tx = LoadF(base, ch + 76), ty = LoadF(base, ch + 88);
    if (Overlay(f, level, Load32(base, ch + 20))) {
      if (f.log) {
        REXLOG_INFO("GFx: {:>{}}depth {} {:08X} at {:.0f},{:.0f}: overlay, stretched", "",
                    level * 2 + 2, Load32(base, ch + 20), ch, tx / kTwips + ox, ty / kTwips + oy);
      }
      Stretch(base, f, ch, ox, oy, moved, capacity, count);
      continue;
    }
    if (f.prompts && level == 0 && Load32(base, ch + 20) == kPromptsDepth) {
      TrackChildren(base, f, ch, ox + tx / kTwips, oy + ty / kTwips, moved, capacity, count);
      continue;
    }
    if (f.markers && level == 0) {
      const uint32_t depth = Load32(base, ch + 20);
      if (TrackedDepth(depth)) {
        Track(base, f, ch, ox, oy, moved, capacity, count);
        continue;
      }
      if (depth == kLockonDepth) {
        TrackChildren(base, f, ch, ox + tx / kTwips, oy + ty / kTwips, moved, capacity, count);
        continue;
      }
    }
    bool fresh;
    Seen& seen = Find(ch, &fresh);
    if (!fresh && (seen.tx != tx || seen.ty != ty)) seen.moved = f.frame;
    seen.tx = tx;
    seen.ty = ty;
    float b[4];
    if (!Bounds(ctx, base, ch, b)) continue;
    for (float& v : b) v /= kTwips;
    b[0] += ox, b[2] += ox, b[1] += oy, b[3] += oy;
    const float w = b[2] - b[0], h = b[3] - b[1];
    float dx = 0.0f, dy = 0.0f;
    int kind = 0;
    const bool moves = f.hud && seen.moved && f.frame - seen.moved < kMovingFrames;
    if (w >= kStageW * 0.9f || h >= kStageH * 0.9f) {
      kind = 6;  // a background, a panel across the screen, a container
    } else if (moves) {
      kind = 5;
      dx = ((b[0] + b[2]) * 0.5f - kStageW * 0.5f) * (f.follow_x - 1.0f);
      dy = ((b[1] + b[3]) * 0.5f - kStageH * 0.5f) * (f.follow_y - 1.0f);
    } else {
      // Near a side, in its half. In the HUD, also what starts near a side
      // and leans to it: a text field wider than its text (the tips: left
      // aligned, as wide as the screen's middle).
      const float cx = (b[0] + b[2]) * 0.5f;
      if ((b[0] <= kStageW * kEdgeZone && b[2] <= kStageW * 0.5f) ||
          (f.hud && b[0] <= kStageW * kEdgeZone && cx < kStageW * 0.45f)) {
        kind = 1, dx = -f.area_x;
      } else if ((b[2] >= kStageW * (1.0f - kEdgeZone) && b[0] >= kStageW * 0.5f) ||
                 (f.hud && b[2] >= kStageW * (1.0f - kEdgeZone) && cx > kStageW * 0.55f)) {
        kind = 2, dx = f.area_x;
      }
      if (b[1] <= kStageH * kEdgeZone && b[3] <= kStageH * 0.5f) {
        dy = -f.area_y;
        if (!kind) kind = 3;
      } else if (b[3] >= kStageH * (1.0f - kEdgeZone) && b[1] >= kStageH * 0.5f) {
        dy = f.area_y;
        if (!kind) kind = 4;
      }
    }
    if (f.log) {
      REXLOG_INFO("GFx: {:>{}}depth {} {:08X} at {:.0f},{:.0f} bounds {:.0f},{:.0f}-{:.0f},{:.0f}: {} {:+.0f},{:+.0f}",
                  "", level * 2 + 2, Load32(base, ch + 20), ch, tx / kTwips + ox, ty / kTwips + oy,
                  b[0], b[1], b[2], b[3], kKinds[kind], dx, dy);
    }
    if (kind == 6) {
      // A HUD container across the screen, unscaled: its pieces one by one.
      const bool plain = LoadF(base, ch + 68) == 1.0f && LoadF(base, ch + 72) == 0.0f &&
                         LoadF(base, ch + 80) == 0.0f && LoadF(base, ch + 84) == 1.0f;
      if ((f.hud || f.qte) && plain && level < 2) {
        LayoutList(ctx, base, f, ch, ox + tx / kTwips, oy + ty / kTwips, level + 1, moved,
                   capacity, count);
      }
      continue;
    }
    if ((dx == 0.0f && dy == 0.0f) || count >= capacity) continue;
    moved[count++] = Keep(base, ch);
    StoreF(base, ch + 76, tx + dx * kTwips);
    StoreF(base, ch + 88, ty + dy * kTwips);
  }
}

// An eyecatch's art (all 38 pictures: 1280x720 with 56 px black bars baked
// in, top and bottom), scaled about the stage's centre. Black or blurred
// sides (blurred by the GPU plugin): with no_letterbox, until its 608 rows
// fill the height, as far as the window's width allows. Fill: until the 608
// rows cover the window, cropped. Stretch: over the window.
void Zoom(uint8_t* base, const Frame& f, uint32_t sprite, Moved* moved, int capacity, int& count) {
  constexpr float kArtH = 608.0f;
  const int sides = g_eyecatch_sides.load(std::memory_order_relaxed);
  const float shown_w = f.follow_x, shown_h = f.follow_y * kStageH / kArtH;  // over the art
  float zoom_x = 1.0f, zoom_y = 1.0f;
  if (sides == 1) {
    zoom_x = zoom_y = std::max(shown_w, shown_h);
  } else if (sides == 2) {
    zoom_x = shown_w;
    zoom_y = shown_h;
  } else if (CutsceneBarsRemoved()) {
    zoom_x = zoom_y = std::min(kStageH / kArtH, f.follow_x);
  }
  if (zoom_x <= 1.0f && zoom_y <= 1.0f) return;
  const uint32_t list = Load32(base, sprite + 196), n = Load32(base, sprite + 200);
  if (!n || n > 1024 || !Readable(list, n * 4)) return;
  const float cx = kStageW * 0.5f * kTwips, cy = kStageH * 0.5f * kTwips;
  for (uint32_t i = 0; i < n && count < capacity; ++i) {
    const uint32_t ch = Load32(base, list + i * 4);
    if (!Readable(ch, 204) || Load32(base, ch + 32) != sprite) continue;
    const Moved k = Keep(base, ch);
    moved[count++] = k;
    for (int j : {0, 1}) StoreF(base, ch + 68 + j * 4, k.m[j] * zoom_x);
    for (int j : {3, 4}) StoreF(base, ch + 68 + j * 4, k.m[j] * zoom_y);
    StoreF(base, ch + 76, cx + (k.m[2] - cx) * zoom_x);
    StoreF(base, ch + 88, cy + (k.m[5] - cy) * zoom_y);
  }
  if (f.log) REXLOG_INFO("GFx:   zoomed {:.3f}x{:.3f} (bars baked in the art)", zoom_x, zoom_y);
}

// Moves the elements of the movie `root` for its draw; fills `moved` (up to
// `capacity`) with what to put back.
int Layout(PPCContext& ctx, uint8_t* base, uint32_t root, Moved* moved, int capacity,
           bool* black) {
  *black = false;
  if (!Readable(root, 160) || !Changed(root)) return 0;
  const float pixel_aspect = g_pixel_aspect.load(std::memory_order_relaxed);
  if (pixel_aspect == 1.0f) return 0;
  Frame f;
  f.extra_x = std::max(0.0f, -LoadF(base, root + 144) / kTwips);
  f.extra_y = std::max(0.0f, -LoadF(base, root + 148) / kTwips);
  if (f.extra_x < 1.0f && f.extra_y < 1.0f) return 0;
  const float area = g_area.load(std::memory_order_relaxed);
  f.area_x = area > 0.0f ? std::min(f.extra_x, std::max(0.0f, (kStageH * area - kStageW) * 0.5f))
                         : f.extra_x;
  f.area_y = area > 0.0f ? std::min(f.extra_y, std::max(0.0f, (kStageW / area - kStageH) * 0.5f))
                         : f.extra_y;
  f.follow_x = (kStageW + 2.0f * f.extra_x) / kStageW;
  f.follow_y = (kStageH + 2.0f * f.extra_y) / kStageH;

  const uint32_t levels = Load32(base, root + 36), level_count = Load32(base, root + 40);
  if (!level_count || level_count > 16 || !Readable(levels, level_count * 8)) return 0;
  int count = 0;
  for (uint32_t l = 0; l < level_count; ++l) {
    const uint32_t sprite = Load32(base, levels + l * 8 + 4);
    if (!Readable(sprite, 204)) continue;
    Movie& movie = FindMovie(base, root, sprite);
    f.frame = ++movie.frame;
    f.hud = movie.hud;
    f.markers = movie.name == "Huds";
    f.qte = movie.name == "Synchronic";
    f.dying = movie.name == "Dying";
    f.prompts = movie.name == "Buttons";
    *black |= movie.black;
    f.log = LogEnabled() && f.frame % 300 == 1;
    if (f.log) {
      REXLOG_INFO("GFx: layout {} ({:08X}) frame {}, extra {:.0f}x{:.0f} area {:.0f}x{:.0f}{}",
                  movie.name, root, f.frame, f.extra_x, f.extra_y, f.area_x, f.area_y,
                  f.hud ? ", HUD" : "");
    }
    if (movie.framed) {
      if (auto show = g_show_framed.load(std::memory_order_relaxed)) {
        show(movie.black ? 56.0 / 720.0 : 0.0);  // an eyecatch's bars
      }
    }
    if (movie.black) {
      Zoom(base, f, sprite, moved, capacity, count);
    } else {
      LayoutList(ctx, base, f, sprite, 0.0f, 0.0f, 0, moved, capacity, count);
    }
  }
  return count;
}

}  // namespace

void SetScaleformMemory(rex::memory::Memory* memory) { g_memory = memory; }

void SetEyecatchSides(int sides, void (*show)(double bars)) {
  g_eyecatch_sides = std::clamp(sides, 0, 3);
  g_show_framed = show;
}

void SetScaleformLayout(double pixel_aspect, double hud_area) {
  const float aspect = pixel_aspect > 0.1 && pixel_aspect < 10.0 ? float(pixel_aspect) : 1.0f;
  const float area = hud_area > 0.0 ? float(std::clamp(hud_area, 1.0, 4.0)) : 0.0f;
  const bool changed = g_pixel_aspect.exchange(aspect) != aspect;
  if ((g_area.exchange(area) != area || changed) && g_memory.load()) {
    REXLOG_INFO("Scaleform: guest pixel aspect {:.4f}, HUD area {}", aspect,
                area > 0.0f ? fmt::format("{:.3f}", area) : std::string("the window's"));
  }
}

}  // namespace asura::game

// GFxMovieRoot::SetViewport(root r3, GViewport* r4).
extern "C" void __imp__sub_82A81BD0(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82A81BD0) {
  const uint32_t root = ctx.r3.u32, vp = ctx.r4.u32;
  asura::game::AdjustViewport(base, root, vp);
  __imp__sub_82A81BD0(ctx, base);
  if (!asura::game::LogEnabled()) return;
  using asura::game::Load32;
  using asura::game::LoadF;
  static uint64_t last[64] = {};
  const uint64_t key = uint64_t(root) << 32 ^ Load32(base, vp + 16) << 16 ^ Load32(base, vp + 20) ^
                       uint64_t(Load32(base, root + 136)) << 60 ^
                       uint64_t(Load32(base, vp + 44)) << 8;
  for (uint64_t k : last) {
    if (k == key) return;
  }
  static int next = 0;
  last[next++ % 64] = key;
  REXLOG_INFO(
      "GFx: viewport root {:08X} buffer {}x{} at {},{} size {}x{} scale {} aspect {} flags {:X} "
      "mode {} align {} visible {:.0f},{:.0f}-{:.0f},{:.0f}",
      root, Load32(base, vp), Load32(base, vp + 4), Load32(base, vp + 8), Load32(base, vp + 12),
      Load32(base, vp + 16), Load32(base, vp + 20), LoadF(base, vp + 40), LoadF(base, vp + 44),
      Load32(base, vp + 48), Load32(base, root + 136), Load32(base, root + 140),
      LoadF(base, root + 144) / 20, LoadF(base, root + 148) / 20, LoadF(base, root + 152) / 20,
      LoadF(base, root + 156) / 20);
}

// GFxMovieRoot::Display(root r3).
extern "C" void __imp__sub_82A7BD88(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82A7BD88) {
  using namespace asura::game;
  const uint32_t root = ctx.r3.u32;
  // Widescreen turned on or off (or the window's shape changed) since the
  // game set this movie's viewport: set again.
  if (Readable(root, 160)) {
    const float aspect = g_pixel_aspect.load(std::memory_order_relaxed);
    if (LoadF(base, root + 64 + 44) != aspect && (aspect != 1.0f || Changed(root))) {
      const PPCContext saved = ctx;
      ctx.r4.u64 = root + 64;
      sub_82A81BD0(ctx, base);
      ctx = saved;
    }
  }
  Moved moved[512];
  bool black;
  const int count = Layout(ctx, base, root, moved, int(std::size(moved)), &black);
  // Its background colour (ARGB, at +2336): opaque, Scaleform fills the
  // visible stage with it first.
  const uint32_t background = black ? Load32(base, root + 2336) : 0;
  if (black) Store32(base, root + 2336, 0xFF000000u);
  __imp__sub_82A7BD88(ctx, base);
  if (black) Store32(base, root + 2336, background);
  for (int i = 0; i < count; ++i) {
    for (int j = 0; j < 6; ++j) StoreF(base, moved[i].ch + 68 + j * 4, moved[i].m[j]);
  }
}
