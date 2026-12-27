// Touch and mouse on the game's menus (scaleform_pointer.h).
//
// GFxMovieRoot (vtable 0x82028C10):
//   +148 Advance sub_82A86F50 (root r3, delta f1, catch-up frames r4);
//   +180 HandleEvent sub_82A77E58 (root r3, GFxEvent* r4); a mouse event is
//     {type +0 (1 move, 2 down, 3 up, 4 wheel), x +4, y +8 (float, the
//     viewport's buffer pixels), wheel +12, button +16, mouse index +20};
//     it's dropped unless the index is below the mouse count at +2484.
//   +64 GViewport: buffer width +0, height +4.
// A movie takes the mouse's state when it advances, so a press and its
// release go in different advances.
#include "scaleform_pointer.h"

#include "gfx_script.h"
#include "qte_prompt_style.h"
#include "scaleform_layout.h"
#include "../input/pad_remap.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

namespace asura::game {
namespace {

using Clock = std::chrono::steady_clock;

struct Pointer {
  uint64_t seq = 0;
  PointerAction action = PointerAction::kMove;
  float x = 0.0f, y = 0.0f;  // 0..1 of the game's picture
  Clock::time_point at;
};

std::mutex g_mutex;
Pointer g_queue[64];   // by seq % size
uint64_t g_next = 1;   // the next event's seq
struct Root {
  uint32_t root = 0;
  uint64_t done = 0;  // the last seq it got
};
Root g_roots[64];
std::atomic<int64_t> g_menu_seen{0};  // Clock ticks; 0 = never
std::atomic<int64_t> g_controls_seen{0};  // the control type page: Clock ticks; 0 = never

int64_t Now() { return Clock::now().time_since_epoch().count(); }

bool MenuMovie(const std::string& name) {
  if (name.empty() || ScaleformHudMovie(name)) return false;
  return name.find("Menu") != std::string::npos || name.find("Option") != std::string::npos ||
         name.find("Collection") != std::string::npos || name.find("Save") != std::string::npos ||
         name.find("Dialog") != std::string::npos || name.find("Title") != std::string::npos ||
         name == "Result";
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

// The events `root` hasn't had yet, up to and including one press (its
// release then waits for the next advance).
int Pending(uint32_t root, Pointer* out, int capacity) {
  std::lock_guard lock(g_mutex);
  Root* slot = nullptr;
  for (Root& r : g_roots) {
    if (r.root == root) slot = &r;
  }
  if (!slot) {
    // A movie seen for the first time: only what comes from now on.
    static uint32_t next_slot = 0;
    slot = &g_roots[next_slot++ % std::size(g_roots)];
    *slot = {root, g_next - 1};
    return 0;
  }
  const auto stale = Clock::now() - std::chrono::milliseconds(500);
  int n = 0;
  uint64_t seq = std::max(slot->done + 1, g_next > std::size(g_queue) ? g_next - std::size(g_queue) : 1);
  for (; seq < g_next && n < capacity; ++seq) {
    const Pointer& p = g_queue[seq % std::size(g_queue)];
    if (p.at < stale) continue;
    out[n++] = p;
    if (p.action == PointerAction::kDown) {
      ++seq;
      break;
    }
  }
  slot->done = seq - 1;
  return n;
}

void Deliver(PPCContext& ctx, uint8_t* base, uint32_t root) {
  Pointer events[16];
  const int n = Pending(root, events, int(std::size(events)));
  if (!n || !ScaleformReadable(root, 2488)) return;
  const std::string name = ScaleformMovieName(base, root);
  const uint32_t vp = root + 64;
  const float width = float(Load32(base, vp)), height = float(Load32(base, vp + 4));
  if (!(width > 0.0f && height > 0.0f)) return;
  if (Load32(base, root + 2484) == 0) {
    // Mouse turned off for this movie: one cursor.
    static std::set<std::string> told;
    if (told.insert(name).second) REXLOG_INFO("Menu taps: {} had no mouse; given one", name);
    Store32(base, root + 2484, 1);
  }
  const uint32_t vtable = Load32(base, root);
  if (!ScaleformReadable(vtable + 180, 4)) return;
  PPCFunc* handle = rex::runtime::ResolveIndirectFunction(Load32(base, vtable + 180));
  if (!handle) return;
  for (int i = 0; i < n; ++i) {
    const PPCContext saved = ctx;
    const uint32_t event = (ctx.r1.u32 - 64) & ~15u;
    ctx.r1.u64 = event - 512;
    Store32(base, event + 0, events[i].action == PointerAction::kMove   ? 1
                             : events[i].action == PointerAction::kDown ? 2
                                                                        : 3);
    StoreF(base, event + 4, events[i].x * width);
    StoreF(base, event + 8, events[i].y * height);
    StoreF(base, event + 12, 0.0f);
    Store32(base, event + 16, 0);  // the left button
    Store32(base, event + 20, 0);  // mouse 0
    ctx.r3.u64 = root;
    ctx.r4.u64 = event;
    handle(ctx, base);
    const uint32_t taken = ctx.r3.u32;
    ctx = saved;
    if (events[i].action != PointerAction::kMove && MenuMovie(name)) {
      REXLOG_DEBUG("Menu taps: {} {} at {:.0f},{:.0f} ({})", name,
                   events[i].action == PointerAction::kDown ? "press" : "release", events[i].x * width,
                   events[i].y * height, taken);
    }
  }
}

// (x, y) in the window at 0..1 of the game's picture: stretched over the
// window with widescreen, else 16:9 in the middle.
void PictureFromWindow(int x, int y, int width, int height, double* px, double* py) {
  const double picture = 16.0 / 9.0 * ScaleformPixelAspect();
  double pw = width, ph = height;
  if (double(width) / height > picture) {
    pw = height * picture;
  } else {
    ph = width / picture;
  }
  *px = (double(x) - (width - pw) / 2.0) / pw;
  *py = (double(y) - (height - ph) / 2.0) / ph;
}

// ---- Taps on a menu's rows ------------------------------------------------
//
// A menu's list: a sprite with two or more shown children (the rows) one
// above the other at the same x; its cursor: a shown element elsewhere in the
// movie standing on one of the rows (the title menu's highlight, ...). All in
// stage pixels.

struct Tap {
  bool pending = false;
  float x = 0.0f, y = 0.0f;  // 0..1 of the picture
  Clock::time_point at;
  bool press_a = true;  // false: a hover, which only moves the cursor
} g_tap;  // under g_mutex

// An element's place: its matrix composed with its parents' (stage pixels).
struct Place {
  float a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0;  // x' = a x + b y + tx, y' = c x + d y + ty
  Place Then(uint8_t* base, uint32_t ch) const {
    const float sx = LoadF(base, ch + 68), shx = LoadF(base, ch + 72), x = LoadF(base, ch + 76) / 20;
    const float shy = LoadF(base, ch + 80), sy = LoadF(base, ch + 84), y = LoadF(base, ch + 88) / 20;
    Place p;
    p.a = a * sx + b * shy;
    p.b = a * shx + b * sy;
    p.c = c * sx + d * shy;
    p.d = c * shx + d * sy;
    p.tx = a * x + b * y + tx;
    p.ty = c * x + d * y + ty;
    return p;
  }
};

bool Shown(uint8_t* base, uint32_t ch) { return Load32(base, ch + 160) & 1; }

// The children of a sprite that belong to it (or none).
int Children(uint8_t* base, uint32_t sprite, uint32_t* out, int capacity) {
  if (!ScaleformReadable(sprite, 204)) return 0;
  const uint32_t list = Load32(base, sprite + 196), n = Load32(base, sprite + 200);
  if (!n || n > 256 || !ScaleformReadable(list, n * 4)) return 0;
  int count = 0;
  for (uint32_t i = 0; i < n && count < capacity; ++i) {
    const uint32_t ch = Load32(base, list + i * 4);
    if (ScaleformReadable(ch, 204) && Load32(base, ch + 32) == sprite) out[count++] = ch;
  }
  return count;
}

// An element's colour transform is at +36 (multiply, add for red, green,
// blue, alpha): its alpha multiplier at +60.
struct Element {
  uint32_t ch = 0;
  uint32_t parent = 0;
  float x = 0, y = 0;  // stage pixels
  int depth = 0;
  float scale_y = 1;   // its height's scale on the stage
  float alpha = 1;     // its opacity on the stage (0: a page faded out)
};
// Opaque enough to be the menu being used: a menu left behind stops part way
// through fading out (OptionMenu's bar at 0.19 after Back).
constexpr float kInUse = 0.5f;

struct MenuList {
  uint32_t sprite = 0;
  float x = 0;
  float left = 0, right = 0;  // its rows' parts reach this far (stage x)
  float rows[32] = {};  // y of each shown row, top to bottom
  int count = 0;
  float gap = 0;        // the smallest gap between rows
  int cursor = -1;      // the row its cursor is on
  // A grid (the extras' pictures: lists alike side by side, the cursor in
  // one): its columns' x, left to right, and the cursor's. One column else.
  float cols[8] = {};
  int ncols = 1;
  int col = 0;
  float dy = 0;         // a grid's cells' middle below their rows' y
  int how = 0;          // how its cursor was found: 2 lit, 1 placed, 0 not
  bool covered = false; // a page is over it
};

// The shown elements of a movie (to a few levels), with their places.
int Elements(uint8_t* base, uint32_t sprite, const Place& at, int level, Element* out, int n,
             int capacity, float alpha = 1.0f) {
  uint32_t kids[128];
  const int count = Children(base, sprite, kids, int(std::size(kids)));
  for (int i = 0; i < count && n < capacity; ++i) {
    if (!Shown(base, kids[i])) continue;
    const Place p = at.Then(base, kids[i]);
    const float a = alpha * std::clamp(LoadF(base, kids[i] + 60), 0.0f, 1.0f);
    if (a < 0.001f) continue;  // unseen (the extras' faded pages would fill `out`)
    out[n++] = {kids[i], sprite, p.tx, p.ty, level, p.d, a};
    if (level < 6) n = Elements(base, kids[i], p, level + 1, out, n, capacity, a);
  }
  return n;
}

bool Inside(const Element* all, int n, uint32_t ch, uint32_t sprite) {
  // Whether `ch` is `sprite` or below it.
  for (int guard = 0; guard < 16 && ch; ++guard) {
    if (ch == sprite) return true;
    uint32_t parent = 0;
    for (int i = 0; i < n; ++i) {
      if (all[i].ch == ch) parent = all[i].parent;
    }
    ch = parent;
  }
  return false;
}

// Which parts of a row show (alpha above 0), in tree order. Hidden parts
// count, as dark, so rows with a part hidden (the extras' "!") line up.
void LitParts(uint8_t* base, uint32_t sprite, int level, bool shown, uint32_t* lit, uint32_t* present,
              int* parts) {
  uint32_t kids[64];
  const int count = Children(base, sprite, kids, int(std::size(kids)));
  for (int i = 0; i < count && *parts < 32; ++i) {
    const bool on = shown && Shown(base, kids[i]);
    if (on) *present |= 1u << *parts;
    if (on && LoadF(base, kids[i] + 60) > 0.05f) *lit |= 1u << *parts;
    ++*parts;
    if (level < 4) LitParts(base, kids[i], level + 1, on, lit, present, parts);
  }
}

// The lists of a movie that have a cursor (up to `capacity`).
// `within`: only lists in that element (a dialog's), if not 0.
int MenuLists(uint8_t* base, uint32_t root, MenuList* out, int capacity, uint32_t within = 0) {
  const uint32_t levels = Load32(base, root + 36);
  if (!ScaleformReadable(levels, 8)) return 0;
  static Element all[1024];  // the game thread only
  const int n = Elements(base, Load32(base, levels + 4), Place{}, 0, all, 0, int(std::size(all)));
  // Candidates, with or without a cursor (a grid's other columns).
  static MenuList cand[32];  // the game thread only
  int found = 0;
  const int most = int(std::size(cand));
  int page[16], pages = 0;  // what may cover a list
  for (int k = 0; k < n && pages < int(std::size(page)); ++k) {
    if (all[k].depth <= 2 && all[k].alpha >= kInUse && Load32(base, all[k].ch + 200) &&
        std::fabs(all[k].x - 640.0f) < 3.0f && std::fabs(all[k].y - 360.0f) < 3.0f &&
        k + 1 < n && all[k + 1].parent == all[k].ch && all[k + 1].alpha >= kInUse) {  // (shows something)
      page[pages++] = k;
    }
  }
  for (int i = 0; i < n && found < most; ++i) {
    if (all[i].alpha < kInUse) continue;
    if (within && !Inside(all, n, all[i].ch, within)) continue;
    // Covered: a page drawn over it (the extras' picture viewer over its
    // grid): in use, near the top of the tree, centred on the stage, after it.
    // (Only for a grid: the title has such a thing over its list.)
    bool covered = false;
    for (int c = 0; c < pages && !covered; ++c) {
      const int k = page[c];
      covered = k > i && !Inside(all, n, all[k].ch, all[i].ch) && !Inside(all, n, all[i].ch, all[k].ch);
    }

    // Its visible children with children of their own, in groups alike (at
    // one x, with as many parts each: the pause menu's bars and its words are
    // two such): a group of two or more may be a list.
    const uint32_t sprite = all[i].ch;
    const auto row = [&](int j) {
      return all[j].parent == sprite && all[j].alpha >= kInUse && Load32(base, all[j].ch + 200);
    };
    const auto alike = [&](int j, int k) {
      // (x within a curve's bow: the extras menu's rows are on an arc)
      return std::fabs(all[j].x - all[k].x) <= 64.0f &&
             Load32(base, all[j].ch + 200) == Load32(base, all[k].ch + 200);
    };
    for (int g = i + 1; g < n && all[g].depth > all[i].depth && found < most; ++g) {
      if (!row(g)) continue;
      bool first = true;
      for (int j = i + 1; j < g && first; ++j) first = !(row(j) && alike(j, g));
      if (!first) continue;
      MenuList l;
      l.covered = covered;
      l.sprite = sprite;
      l.x = all[g].x;
      l.left = l.right = l.x;
      struct Light {
        float y;
        uint32_t lit;      // bit = part
        uint32_t present;  // parts shown (a marker some rows hide can't be the light)
        int parts;
      } lights[32];
      float low = 0.0f, high = 0.0f;  // its rows' parts' y, from the row's
      float on = -1.0f;  // a member on another's row: the cursor (the pause dialogs')
      int ons = 0;
      for (int j = g; j < n && all[j].depth > all[i].depth && l.count < int(std::size(l.rows)); ++j) {
        if (!row(j) || !alike(j, g)) continue;
        bool again = false;
        for (int r = 0; r < l.count; ++r) again |= std::fabs(l.rows[r] - all[j].y) < 2.0f;
        if (again) {
          on = all[j].y;
          ++ons;
          continue;
        }
        // Which of its parts show (alpha above 0), in order.
        Light& light = lights[l.count];
        light = {all[j].y, 0, 0, 0};
        for (int k = j + 1; k < n && all[k].depth > all[j].depth; ++k) {
          if (all[k].alpha < kInUse) continue;
          l.left = std::min(l.left, all[k].x);
          l.right = std::max(l.right, all[k].x);
          low = std::min(low, all[k].y - all[j].y);
          high = std::max(high, all[k].y - all[j].y);
        }
        l.left = std::min(l.left, all[j].x);
        l.right = std::max(l.right, all[j].x);
        LitParts(base, all[j].ch, 0, true, &light.lit, &light.present, &light.parts);
        l.rows[l.count++] = all[j].y;
      }
      if (l.count < 2) continue;
      std::sort(l.rows, l.rows + l.count);
      // Evenly spaced.
      l.gap = 1e9f;
      float widest = 0.0f;
      for (int r = 1; r < l.count; ++r) {
        l.gap = std::min(l.gap, l.rows[r] - l.rows[r - 1]);
        widest = std::max(widest, l.rows[r] - l.rows[r - 1]);
      }
      if (l.gap < 12.0f || l.gap > 140.0f || widest - l.gap > 6.0f) continue;
      l.dy = low < 1e8f ? (low + high) / 2 : 0.0f;  // (an arc: 58-61)
      // The selected row, for a menu that lights it in place (options): every
      // row has the same parts, and some part shows in that row only.
      int selected = -1;
      bool same_parts = true;
      for (int r = 1; r < l.count; ++r) same_parts &= lights[r].parts == lights[0].parts;
      for (int part = 0; same_parts && part < lights[0].parts; ++part) {
        int lit = 0, lit_row = -1;
        bool everywhere = true;
        for (int r = 0; r < l.count; ++r) everywhere &= (lights[r].present >> part) & 1;
        if (!everywhere) continue;
        for (int r = 0; r < l.count; ++r) {
          if (lights[r].lit & (1u << part)) ++lit, lit_row = r;
        }
        if (lit != 1) continue;
        if (selected >= 0 && selected != lit_row) {
          selected = -1;  // parts that disagree: not a selection
          break;
        }
        selected = lit_row;
      }
      if (selected >= 0) {
        for (int r = 0; r < l.count; ++r) {
          if (l.rows[r] == lights[selected].y) l.cursor = r;
        }
        l.how = 2;
        cand[found++] = l;
        continue;
      }
      if (ons == 1) {
        for (int r = 0; r < l.count; ++r) {
          if (std::fabs(l.rows[r] - on) < 2.0f) l.cursor = r;
        }
        l.how = 1;
        cand[found++] = l;
        continue;
      }
      // Else its cursor: a shown element with children, not in the list, on a row.
      // Not one centred on the list (the options menu's ring) if there's another:
      // that one is on the middle row whatever is chosen.
      const float middle = (l.rows[0] + l.rows[l.count - 1]) / 2;
      for (int k = 0; k < n; ++k) {
        if (!Load32(base, all[k].ch + 200) || all[k].alpha < 0.01f ||
            std::fabs(all[k].x - l.x) > 20.0f) {
          continue;
        }
        if (Inside(all, n, all[k].ch, l.sprite) || Inside(all, n, l.sprite, all[k].ch)) continue;
        for (int r = 0; r < l.count; ++r) {
          if (std::fabs(all[k].y - l.rows[r]) >= 3.0f) continue;
          if (l.cursor < 0 || std::fabs(l.rows[l.cursor] - middle) < 1.0f) l.cursor = r;
        }
      }
      // (None while a dialog is over the menu: it has the pad.)
      l.how = l.cursor >= 0 ? 1 : 0;
      cand[found++] = l;
    }
  }
  // Lists alike in one sprite (the same rows) side by side are a grid's
  // columns: one list, its cursor where the best found one is.
  const auto same_rows = [](const MenuList& a, const MenuList& b) {
    if (a.sprite != b.sprite || a.count != b.count) return false;
    for (int r = 0; r < a.count; ++r) {
      if (std::fabs(a.rows[r] - b.rows[r]) > 2.0f) return false;
    }
    return true;
  };
  bool used[std::size(cand)] = {};
  int lists = 0;
  for (int i = 0; i < found && lists < capacity; ++i) {
    if (used[i]) continue;
    int best = i, columns = 0;
    for (int j = i; j < found; ++j) {
      if (used[j] || !same_rows(cand[i], cand[j])) continue;
      used[j] = true;
      ++columns;
      if (cand[j].how > cand[best].how) best = j;
    }
    if (!cand[best].how) continue;  // no cursor
    if (columns > 1 && cand[best].covered) continue;
    MenuList l = cand[best];
    l.ncols = 0;
    if (columns > 1) {
      for (int j = i; j < found && l.ncols < int(std::size(l.cols)); ++j) {
        if (!same_rows(cand[i], cand[j])) continue;
        // (One column per x: a list found twice is one.)
        bool again = false;
        for (int c = 0; c < l.ncols; ++c) again |= std::fabs(l.cols[c] - cand[j].x) < 2.0f;
        if (again) continue;
        l.cols[l.ncols++] = cand[j].x;
        l.left = std::min(l.left, cand[j].left);
        l.right = std::max(l.right, cand[j].right);
      }
      std::sort(l.cols, l.cols + l.ncols);
    }
    if (l.ncols < 2) {
      l.ncols = 1;
      l.cols[0] = l.x;
      l.dy = 0.0f;  // (a list's rows are where its words are)
    }
    for (int c = 0; c < l.ncols; ++c) {
      if (std::fabs(l.cols[c] - cand[best].x) < 2.0f) l.col = c;
    }
    out[lists++] = l;
  }
  return lists;
}

// The bottom bar's prompts ("Select", "OK", "Back", the episode menu's
// "Previous" and "Next", the pictures' "Zoom in": an item per prompt, left to right, its words a text
// field whose character id says which: the menus share them). A tap on OK
// presses A, on Back B, on Previous LB, on Next RB, on Zoom in Y, on Select
// nothing.
// Returns the pad control, -2 for nothing, or -1 off the prompts.
constexpr uint32_t kPromptOk = 0x62, kPromptBack = 0x63, kPromptSelect = 0x6C,
                   kPromptPrevious = 0x66, kPromptNext = 0x67, kPromptZoom = 0x65;

int PromptControl(uint32_t what) {
  switch (what) {
    case kPromptOk: return input::kPadA;
    case kPromptBack: return input::kPadB;
    case kPromptPrevious: return input::kPadLB;
    case kPromptNext: return input::kPadRB;
    case kPromptZoom: return input::kPadY;
    case kPromptSelect: return -2;
    default: return -1;
  }
}
const char* PromptName(uint32_t what) {
  switch (what) {
    case kPromptOk: return "OK";
    case kPromptBack: return "Back";
    case kPromptPrevious: return "Previous";
    case kPromptNext: return "Next";
    case kPromptZoom: return "Zoom in";
    default: return "Select";
  }
}

int PromptAt(uint8_t* base, uint32_t root, float x, float y) {
  const uint32_t levels = Load32(base, root + 36);
  if (!ScaleformReadable(levels, 8)) return -1;
  static Element all[1024];  // the game thread only
  const int n = Elements(base, Load32(base, levels + 4), Place{}, 0, all, 0, int(std::size(all)));
  const auto kind = [&](uint32_t ch) {
    uint32_t sub[2];
    return Children(base, ch, sub, 2) ? Load32(base, sub[0] + 16) : 0u;
  };
  for (int j = 0; j < n; ++j) {
    if (all[j].alpha < kInUse || all[j].y < 615.0f || all[j].y > 685.0f) continue;
    if (std::fabs(y - all[j].y) > 24.0f || x < all[j].x - 20.0f) continue;
    const uint32_t what = kind(all[j].ch);
    if (PromptControl(what) == -1) {
      if (what && x < all[j].x + 100.0f) {
        REXLOG_DEBUG("Menu taps: {} prompt {:x} at {:.0f},{:.0f}: unknown", ScaleformMovieName(base, root),
                     what, all[j].x, all[j].y);
      }
      continue;
    }
    // To the next prompt on its right (or a word's width).
    float to = all[j].x + 130.0f;
    for (int k = 0; k < n; ++k) {
      if (k != j && all[k].parent == all[j].parent && all[k].alpha >= kInUse &&
          std::fabs(all[k].y - all[j].y) < 2.0f && all[k].x > all[j].x + 12.0f &&
          kind(all[k].ch)) {
        to = std::min(to, all[k].x - 20.0f);
      }
    }
    if (x > to) continue;
    REXLOG_DEBUG("Menu taps: {} {} at {:.0f},{:.0f}", ScaleformMovieName(base, root),
                 PromptName(what), all[j].x, all[j].y);
    return PromptControl(what);
  }
  return -1;
}

// The row being gone to: Up/Down (all the rows at once) until the cursor is on it.
struct Goal {
  uint32_t root = 0;
  uint32_t sprite = 0;
  float y = 0;          // the row (stage pixels)
  int col = 0;          // a grid's column
  int presses = 0;
  float last_cursor = -1;  // the cursor's row y at the last look (it must settle)
  Clock::time_point next, until;
  float pressed_from = -1;  // the cursor's row when Up/Down was last pressed
  Clock::time_point pressed_at;
  bool press_a = true;  // A once there (a tap), or not (a hover)
  int unmoved = 0;      // presses that didn't move the cursor
  Clock::time_point missing;  // when its list was last not found (else 0)
} g_goal;  // the game thread only

// Arrow keys as the movie gets the pad's d-pad from the game (GFxKeyEvent:
// KeyDown 5 / KeyUp 6, the key code at +4).
constexpr uint32_t kKeyLeft = 37, kKeyUp = 38, kKeyRight = 39, kKeyDown = 40;

// `key` pressed and let go `times` times into the movie at once, through
// GFxMovieRoot::HandleEvent: its menu's input handler takes each as a press
// of the pad (moving its cursor a row each), all before this advance, so the
// cursor lands on the row with no steps between.
void PressKeys(PPCContext& ctx, uint8_t* base, uint32_t root, uint32_t key, int times) {
  const uint32_t vtable = Load32(base, root);
  if (!ScaleformReadable(vtable + 180, 4)) return;
  PPCFunc* handle = rex::runtime::ResolveIndirectFunction(Load32(base, vtable + 180));
  if (!handle) return;
  for (int i = 0; i < times * 2; ++i) {
    const PPCContext saved = ctx;
    const uint32_t event = (ctx.r1.u32 - 64) & ~15u;
    ctx.r1.u64 = event - 512;
    for (uint32_t off = 0; off < 32; off += 4) Store32(base, event + off, 0);
    Store32(base, event + 0, i % 2 ? 6 : 5);
    Store32(base, event + 4, key);
    ctx.r3.u64 = root;
    ctx.r4.u64 = event;
    handle(ctx, base);
    ctx = saved;
  }
}

// ---- Menus through their own ActionScript ---------------------------------
//
// The menus the hooks know: their items, cursor and the methods that move it,
// called as their pad handlers would (gfx_script.h). The rest go by their
// pictures (MenuLists, below).
//
// The dialog (BCDialog: _root.mcInst_CmnDialog in each movie, the Common
// movie's own included; its code is Common's): its timeline's tl_opend (open
// and taking the pad), tl_type (2: a choice), tl_cancel (B closes it); the
// choices a Menu.Selector at .mcInst_Dialog.mcInst_Select (items
// mcInst_Sel1.., m_items, m_cursor) moved by the dialog's AddCursor(n). A
// Yes/No: Yes 0, No 1.
// The episode menu (ChapterMenu) _root.mcInst_Main (ChapterMain: m_state 0
// the list, 1 an episode's panel, 2 its record, 3 a message; m_input):
//   the list .mcInst_Bar (ChapterSelector): rows mcInst_Bar0..4 showing
//     m_select from m_selectTop, m_cursor; AddCursor(n, false); AddPage(n)
//     the part (m_episode: the parts), its arrows
//     .mcInst_Base.mcInst_Cursor.mcInst_CursorL / R;
//   the panel .mcInst_Detail (ChapterDetail: m_state 0 PLAY / RECORD, 1 the
//     missions, 2 the dialog): .mcInst_Sammary.mcInst_Sel1.., m_items,
//     m_cursor, AddCursor(n);
//   the missions .mcInst_Mission (AddCursor(n), IsOpend()) .mcInst_List
//     (MissionList: mcInst_Sel1.., m_items, m_cursor).
// The title menu (TitleMenu): _root.mcInst_Main.mcInst_Select.mcInst_Select
// (Menu.TitleSelector: m_state 0 "press start", 1 the list, others its
// dialogs; m_input; mcInst_Sel1.., m_items, m_cursor, AddCursor(n)).
// The options (OptionMenu) _root.mcInst_Main (OptionMain: m_state 1 the
// list has the pad, 7 a part's settings; others opening, closing, saving):
//   the list .mcInst_Ling_L.mcInst_Select.mcInst_Select (OptionSelector:
//     mcInst_Sel1.., m_items, m_cursor, SetTopSelect(n): no sound);
//   the parts .mcInst_Ling_R.mcInst_Details.mcInst_Details (OptionDetails:
//     m_clauseId 0 difficulty .. 6 defaults; part n at .mcInst_Detail<n+1>,
//     3 the control type, 6 a dialog). The difficulty: .mcInst_Select
//     .mcInst_Sel1..3, m_details, m_cursor, SetSelect(n) (no sound). The
//     others (OptionDetail): rows mcInst_Title1.. over their values
//     mcInst_Sel1.., m_details, m_cursor, SetSelect(n), SetOptionSelect(n)
//     (the value by n; a choice wraps).
// The pause menu (PauseMenu) _root.mcInst_Main (PauseMain: m_proc 0 the
// list, 1 a setting; m_input):
//   the list .mcInst_Select.mcInst_Select.mcInst_Select (PauseMenu.Selector:
//     mcInst_Sel1.., m_items, m_cursor, AddCursor(n); m_proc 0 the menu, 10
//     the controls' list, whose pad handler also shows the part: moved by
//     the pad's keys there; others its dialog);
//   the settings .mcInst_Option (PauseMenu.OptionSelector: m_menuType 1 the
//     camera, 2 vibration, 3 the control type; SetOptionSelect(n) the
//     vibration's): the camera .mcInst_Option.mcInst_Camera (DetailCamera:
//     rows mcInst_Sel1.., m_details, m_cursor, SetSelect(n),
//     SetOptionSelect(n)), vibration .mcInst_Option.mcInst_Vibration.
// A value: a choice's two clips mcInst_ChoiceL / R (OptionMenu) or
// .mcInst_Select.mcInst_TextL / R (the pause menu), 0 / 1; a slider's
// cursor .mcInst_ModulateCursor at (value - (max - 1) / 2) * 18 in its
// parent (GetParam, GetParamMax).

// GFx key codes of the pad's A / B (gfx.managers.InputDelegate).
constexpr uint32_t kKeyPadA = 96, kKeyPadB = 97;

struct ScriptList {
  std::string item;     // an item's clip but its number
  int first = 1;        // the first item's number
  int count = 0;
  int cursor = -1;      // the item the cursor is on
  std::string move;     // moves the cursor by n
  bool repeat = false;  // `move` takes (n, bRepeat)
  int no = -1;          // the item Back decides (a Yes/No with no cancel), or -1
  std::string alt;      // the items' other clips (their titles), or none
  bool keys = false;    // moved by the pad's up / down instead of `move`
  bool sound = false;   // `move` makes no sound: the menu's select sound after
  std::string adjust;   // changes the item's value by n (a setting), or none
};

struct ScriptMenu {
  bool ready = false;        // it has the pad (not opening or closing)
  ScriptList list;           // the list that has the pad (count 0: none)
  std::string prev, next;    // clips that page back / on (the episode menu's arrows)
  std::string page;          // the method paging by n
};

const std::string kDialog = "_root.mcInst_CmnDialog";
const std::string kChapter = "_root.mcInst_Main";

// A list of items `item`1.. counted and moved by the clip `at` (m_items,
// m_cursor).
ScriptList ListOf(GfxScript& as, const std::string& at, const std::string& count, const std::string& move) {
  return {at + ".mcInst_Sel", 1, int(as.Number(at + "." + count + ".length", 0)), int(as.Number(at + ".m_cursor")),
          at + "." + move};
}

bool LookAtTitle(GfxScript& as, ScriptMenu* m) {
  const std::string sel = "_root.mcInst_Main.mcInst_Select.mcInst_Select";
  const GfxValue state = as.Get(sel + ".m_state");
  // "Press start": a tap is Start, as anywhere.
  if (!state.defined() || state.Number() == 0) return false;
  m->ready = state.Number() == 1 && as.Truthy(sel + ".m_input");
  if (m->ready) m->list = ListOf(as, sel, "m_items", "AddCursor");
  return true;
}

bool LookAtOptions(GfxScript& as, ScriptMenu* m) {
  const std::string main = "_root.mcInst_Main";
  const GfxValue state = as.Get(main + ".m_state");
  if (!state.defined()) return false;
  if (as.Number(main + ".mcInst_Ling_R.mcInst_Details.mcInst_Details.m_clauseId", -1) == 3) {
    g_controls_seen = Now();
  }
  if (state.Number() == 1) {
    const std::string sel = main + ".mcInst_Ling_L.mcInst_Select.mcInst_Select";
    m->ready = as.Truthy(sel + ".m_input");
    m->list = ListOf(as, sel, "m_items", "SetTopSelect");
    m->list.sound = true;
  } else if (state.Number() == 7) {
    const std::string details = main + ".mcInst_Ling_R.mcInst_Details.mcInst_Details";
    const int clause = int(as.Number(details + ".m_clauseId"));
    const std::string part = details + ".mcInst_Detail" + std::to_string(clause + 1);
    m->ready = as.Truthy(part + ".m_input");
    if (clause == 0) {
      m->list = {part + ".mcInst_Select.mcInst_Sel", 1, int(as.Number(part + ".m_details.length", 0)),
                 int(as.Number(part + ".m_cursor")), part + ".SetSelect"};
      m->list.sound = true;
    } else if (clause != 3 && clause < 6) {
      m->list = ListOf(as, part, "m_details", "SetSelect");
      m->list.alt = part + ".mcInst_Title";
      m->list.adjust = part + ".SetOptionSelect";
    }
  }
  return true;
}

bool LookAtPause(GfxScript& as, ScriptMenu* m) {
  const std::string main = "_root.mcInst_Main";
  const GfxValue proc = as.Get(main + ".m_proc");
  if (!proc.defined()) return false;
  // The controls' list (its part shown with the cursor), or the control type.
  if ((proc.Number() == 0 && as.Number(main + ".mcInst_Select.mcInst_Select.mcInst_Select.m_proc") == 10) ||
      (proc.Number() == 1 && as.Number(main + ".mcInst_Option.m_menuType") == 3)) {
    g_controls_seen = Now();
  }
  m->ready = as.Truthy(main + ".m_input");
  if (!m->ready) return true;
  if (proc.Number() == 0) {
    const std::string sel = main + ".mcInst_Select.mcInst_Select.mcInst_Select";
    const int at = int(as.Number(sel + ".m_proc"));
    if (at != 0 && at != 10) {
      m->ready = false;  // its dialog opening, or chosen
      return true;
    }
    m->list = ListOf(as, sel, "m_items", "AddCursor");
    m->list.keys = at == 10;
  } else if (proc.Number() == 1) {
    const std::string option = main + ".mcInst_Option";
    const int type = int(as.Number(option + ".m_menuType"));
    if (type == 1) {
      const std::string camera = option + ".mcInst_Option.mcInst_Camera";
      m->list = ListOf(as, camera, "m_details", "SetSelect");
      m->list.adjust = camera + ".SetOptionSelect";
    } else if (type == 2) {
      m->list = {option + ".mcInst_Option.mcInst_Vibration", -1, 1, 0};
      m->list.adjust = option + ".SetOptionSelect";
    }
  }
  return true;
}

// The game over menu (GameOverMenu): a SceneMenu whose mcInst_Select is a
// Menu.GameOverSelector (m_proc CCD_PROC_DEFAULT the list; others deciding,
// its dialogs, the last message; m_input; mcInst_Sel1.., m_items, m_cursor,
// AddCursor(n)). Where the SceneMenu sits is looked for once.
bool LookAtGameOver(GfxScript& as, ScriptMenu* m) {
  static std::string found;
  if (found.empty()) {
    for (const char* at : {"_root.mcInst_Main.mcInst_Select", "_root.mcInst_Select",
                           "_root.mcInst_Main.mcInst_Select.mcInst_Select", "_root.mcInst_Menu.mcInst_Select"}) {
      if (as.Get(std::string(at) + ".m_items").defined()) {
        found = at;
        REXLOG_DEBUG("Menus: the game over list at {}", found);
        break;
      }
    }
    if (found.empty()) return false;
  }
  const GfxValue proc = as.Get(found + ".m_proc");
  if (!proc.defined()) return false;
  const GfxValue idle = as.Get(found + ".CCD_PROC_DEFAULT");
  m->ready = proc.Number() == (idle.defined() ? idle.Number() : 0) && as.Truthy(found + ".m_input");
  if (m->ready) m->list = ListOf(as, found, "m_items", "AddCursor");
  return true;
}

// Whether the movie's menu is one the hooks know; what has the pad if so.
bool LookAt(GfxScript& as, const std::string& name, ScriptMenu* m) {
  if (as.Truthy(kDialog + ".tl_opend")) {
    // A message (no choices): a tap is OK, as for any menu.
    if (as.Number(kDialog + ".tl_type") != 2) return false;
    const std::string sel = kDialog + ".mcInst_Dialog.mcInst_Select";
    m->ready = true;
    m->list = {sel + ".mcInst_Sel", 1, int(as.Number(sel + ".m_items.length", 0)),
               int(as.Number(sel + ".m_cursor")), kDialog + ".AddCursor"};
    if (m->list.count == 2 && !as.Truthy(kDialog + ".tl_cancel")) m->list.no = 1;
    return true;
  }
  if (name == "TitleMenu") return LookAtTitle(as, m);
  if (name == "OptionMenu") return LookAtOptions(as, m);
  if (name == "PauseMenu") return LookAtPause(as, m);
  if (name == "GameOverMenu") return LookAtGameOver(as, m);
  if (name != "ChapterMenu" || !as.Get(kChapter + ".m_state").defined()) return false;
  m->ready = as.Truthy(kChapter + ".m_input");
  if (!m->ready) return true;
  switch (int(as.Number(kChapter + ".m_state"))) {
    case 0: {
      const std::string bar = kChapter + ".mcInst_Bar";
      const int top = int(as.Number(bar + ".m_selectTop", 0));
      const int rows = std::min(5, int(as.Number(bar + ".m_select.length", 0)) - top);
      m->list = {bar + ".mcInst_Bar", 0, std::max(rows, 0), int(as.Number(bar + ".m_cursor")) - top,
                 bar + ".AddCursor", true};
      if (as.Number(bar + ".m_episode.length", 0) > 1) {
        const std::string arrows = kChapter + ".mcInst_Base.mcInst_Cursor";
        m->prev = arrows + ".mcInst_CursorL";
        m->next = arrows + ".mcInst_CursorR";
        m->page = bar + ".AddPage";
      }
      break;
    }
    case 1: {
      const std::string detail = kChapter + ".mcInst_Detail";
      const int state = int(as.Number(detail + ".m_state"));
      if (state == 0) {
        m->list = {detail + ".mcInst_Sammary.mcInst_Sel", 1, int(as.Number(detail + ".m_items.length", 0)),
                   int(as.Number(detail + ".m_cursor")), detail + ".AddCursor"};
      } else if (state == 1) {
        const std::string missions = kChapter + ".mcInst_Mission";
        GfxValue open;
        as.Call(missions + ".IsOpend", {}, &open);
        if (!open.Truthy()) {
          m->ready = false;
          break;
        }
        m->list = {missions + ".mcInst_List.mcInst_Sel", 1,
                   int(as.Number(missions + ".mcInst_List.m_items.length", 0)),
                   int(as.Number(missions + ".mcInst_List.m_cursor")), missions + ".AddCursor"};
      } else {
        m->ready = false;  // its dialog opening
      }
      break;
    }
    default: break;  // the record: nothing to point at
  }
  return true;
}

// The item of `l` under the stage point (x, y), or -1: on its shapes, else
// in its bounds (an item of words only).
// Item i's clip (`alt`: its other one); a list of one (first < 0) is the clip.
std::string ItemClip(const ScriptList& l, int i, bool alt = false) {
  const std::string& item = alt ? l.alt : l.item;
  return l.first < 0 ? item : item + std::to_string(l.first + i);
}

// The stage x (or y) in the clip at `path`'s own space (its parents' _x,
// _xscale undone: the menus turn none of theirs).
float Local(GfxScript& as, const std::string& path, float v, bool y = false) {
  for (size_t at = 0; at != std::string::npos;) {
    at = path.find('.', at + 1);
    const std::string clip = path.substr(0, at);
    const double scale = as.Number(clip + (y ? "._yscale" : "._xscale"), 100.0);
    v = float((v - as.Number(clip + (y ? "._y" : "._x"), 0.0)) / (scale != 0.0 ? scale / 100.0 : 1.0));
  }
  return v;
}

// The item of `l` under the stage point (x, y), or -1: on its label (its
// mcInst_Text), else on its shapes, else in its bounds (an item of words
// only). Items whose clips overlap (the title menu's glow) go by the nearest
// row.
int ItemAt(GfxScript& as, const ScriptList& l, float x, float y) {
  // Each way in turn; of the items it finds, the row nearest y. Many found
  // (clips over each other) and none within 3/4 of a row: off the list.
  const float spacing = l.count > 1 ? std::fabs(float(as.Number(ItemClip(l, 1) + "._y", 0) -
                                                      as.Number(ItemClip(l, 0) + "._y", 0)))
                                    : 0.0f;
  for (int way = 0; way < 4; ++way) {
    const bool shape = way % 2 == 0, label = way < 2;
    int best = -1, found = 0;
    float nearest = 0.0f;
    for (int i = 0; i < l.count; ++i) {
      const std::string clip = ItemClip(l, i);
      const bool hit = label ? as.Hit(clip + ".mcInst_Text", x, y, shape)
                             : as.Hit(clip, x, y, shape) || (!l.alt.empty() && as.Hit(ItemClip(l, i, true), x, y, shape));
      if (!hit) continue;
      ++found;
      const size_t dot = clip.rfind('.');
      const float away = dot == std::string::npos
                             ? 0.0f
                             : std::fabs(Local(as, clip.substr(0, dot), y, true) - float(as.Number(clip + "._y", 0)));
      if (best < 0 || away < nearest) best = i, nearest = away;
    }
    if (found > 1 && spacing > 0.0f && nearest > spacing * 0.75f) return -1;
    if (best >= 0) return best;
  }
  return -1;
}

void MoveTo(PPCContext& ctx, uint8_t* base, uint32_t root, GfxScript& as, const ScriptList& l, int i) {
  if (i == l.cursor || l.cursor < 0) return;
  if (l.keys) {
    PressKeys(ctx, base, root, i > l.cursor ? kKeyDown : kKeyUp, std::abs(i - l.cursor));
    return;
  }
  if (l.repeat) {
    as.Call(l.move, {i - l.cursor, false});
  } else {
    as.Call(l.move, {i - l.cursor});
  }
  if (l.sound && !as.Call("_global.BCGame.PlaySoundSelect")) as.Call("BCGame.PlaySoundSelect");
}

// A tap on item i's value (a setting): a choice's side, or a slider's step,
// set through `adjust`. Whether it was on one.
bool SetValueAt(GfxScript& as, const ScriptList& l, int i, float x, float y) {
  if (l.adjust.empty()) return false;
  const std::string row = ItemClip(l, i);
  GfxValue now;
  if (!as.Call(row + ".GetParam", {}, &now) || !now.defined()) return false;
  const int value = int(now.Number());
  int want = -1;
  for (const std::string space : {row + ".mcInst_Modulate", row}) {
    if (want >= 0 || !as.Get(space + ".mcInst_ModulateCursor").defined()) continue;
    if (!as.Hit(space, x, y, false)) return false;
    GfxValue most;
    as.Call(row + ".GetParamMax", {}, &most);
    const int max = std::max(2, int(most.Number(10)));
    want = std::clamp(int(std::lround(Local(as, space, x) / 18.0f + (max - 1) / 2.0f)), 0, max - 1);
  }
  for (const std::string choice : {row + ".mcInst_Choice", row + ".mcInst_Select.mcInst_Text"}) {
    for (const bool shape : {true, false}) {
      if (want < 0 && as.Hit(choice + "L", x, y, shape)) want = 0;
      if (want < 0 && as.Hit(choice + "R", x, y, shape)) want = 1;
    }
  }
  if (want < 0) return false;
  if (want != value) as.Call(l.adjust, {want - value});
  return true;
}

// The pad's button the menus decide with (BCGame.GAMEPAD_DECIDE: B where
// the game says so, else A).
uint32_t DecideKey(GfxScript& as) {
  std::string key = as.Get("_global.BCGame.GAMEPAD_DECIDE").text;
  if (key.empty()) key = as.Get("BCGame.GAMEPAD_DECIDE").text;
  return key.find("gamepad_B") != std::string::npos ? kKeyPadB : kKeyPadA;
}

enum class Scripted { kNo, kWait, kTaken };

Scripted ScriptTap(PPCContext& ctx, uint8_t* base, uint32_t root, const Tap& tap, float x, float y) {
  const std::string name = ScaleformMovieName(base, root);
  GfxScript as(ctx, base, root);
  ScriptMenu m;
  if (!LookAt(as, name, &m)) return Scripted::kNo;
  if (!m.ready) {
    // Opening or closing: a tap waits a moment for it, a hover doesn't.
    return tap.press_a && Clock::now() < tap.at + std::chrono::milliseconds(600) ? Scripted::kWait
                                                                                 : Scripted::kTaken;
  }
  if (tap.press_a && !m.page.empty()) {
    for (const int way : {-1, 1}) {
      const std::string& arrow = way < 0 ? m.prev : m.next;
      if (as.Hit(arrow, x, y, true) || as.Hit(arrow, x, y, false)) {
        as.Call(m.page, {way});
        REXLOG_DEBUG("Menu taps: {} {} part", name, way < 0 ? "previous" : "next");
        return Scripted::kTaken;
      }
    }
  }
  const int i = ItemAt(as, m.list, x, y);
  if (i < 0) return Scripted::kTaken;  // between its items: nothing
  MoveTo(ctx, base, root, as, m.list, i);
  if (tap.press_a && !m.list.adjust.empty()) {
    // A setting: a tap on its value sets it; on its title, nothing more.
    if (SetValueAt(as, m.list, i, x, y)) REXLOG_DEBUG("Menu taps: {} value of {}", name, ItemClip(m.list, i));
    return Scripted::kTaken;
  }
  if (tap.press_a) PressKeys(ctx, base, root, DecideKey(as), 1);
  if (tap.press_a || i != m.list.cursor) {
    REXLOG_DEBUG("Menu taps: {} {} {} of {} ({}, cursor was on {})", name, tap.press_a ? "decide" : "to",
                 i, m.list.count, m.list.item, m.list.cursor);
  }
  return Scripted::kTaken;
}

// Back pressed (PostMenuBack), for a moment: a Yes/No with no cancel takes it
// as No.
Clock::time_point g_back;  // under g_mutex

// The wheel's steps not yet given to a menu (PostMenuWheel; + down).
int g_wheel = 0;  // under g_mutex
Clock::time_point g_wheel_at;

// The wheel: the pad's up / down, a row a step.
void MenuWheel(PPCContext& ctx, uint8_t* base, uint32_t root) {
  int steps;
  {
    std::lock_guard lock(g_mutex);
    if (g_wheel != 0 && Clock::now() > g_wheel_at + std::chrono::milliseconds(500)) g_wheel = 0;  // stale
    steps = std::exchange(g_wheel, 0);
  }
  if (steps == 0) return;
  PressKeys(ctx, base, root, steps > 0 ? kKeyDown : kKeyUp, std::min(std::abs(steps), 8));
  REXLOG_DEBUG("Menu taps: wheel {} rows {}", std::abs(steps), steps > 0 ? "down" : "up");
}

void ScriptBack(PPCContext& ctx, uint8_t* base, uint32_t root) {
  {
    std::lock_guard lock(g_mutex);
    if (g_back == Clock::time_point{}) return;
    if (Clock::now() > g_back + std::chrono::milliseconds(300)) {
      g_back = {};
      return;
    }
  }
  GfxScript as(ctx, base, root);
  ScriptMenu m;
  if (!LookAt(as, ScaleformMovieName(base, root), &m) || !m.ready || m.list.no < 0) return;
  {
    std::lock_guard lock(g_mutex);
    g_back = {};
  }
  MoveTo(ctx, base, root, as, m.list, m.list.no);
  PressKeys(ctx, base, root, DecideKey(as), 1);
  REXLOG_DEBUG("Menu taps: {} back: no (item {})", ScaleformMovieName(base, root), m.list.no);
}

// How far x is from a list's rows: 0 over their parts (from its x to the
// right of its rightmost part, the episode menu's banners), else to its x.
float Away(const MenuList& l, float x) {
  if (x >= l.left - 20.0f && x <= l.right + 60.0f) return 0.0f;
  return std::fabs(x - l.x);
}

// The row of one of `lists` under the stage point (x, y): the list nearest in
// x whose rows span y. Null if none.
const MenuList* RowAt(const MenuList* lists, int count, float x, float y, int* row, int* col) {
  const MenuList* hit = nullptr;
  for (int i = 0; i < count; ++i) {
    const MenuList& l = lists[i];
    const float cy = y - l.dy;
    if (Away(l, x) > 260.0f || cy < l.rows[0] - l.gap / 2 ||
        cy > l.rows[l.count - 1] + l.gap / 2) {
      continue;
    }
    if (l.ncols > 1 && Away(l, x) > 0.0f) continue;  // a grid: on it only
    if (hit && Away(l, x) >= Away(*hit, x)) continue;
    hit = &l;
    *row = 0;
    for (int r = 1; r < l.count; ++r) {
      if (std::fabs(cy - l.rows[r]) < std::fabs(cy - l.rows[*row])) *row = r;
    }
    // A grid's column: the last starting left of x (its cells' x is their left).
    *col = 0;
    for (int c = 1; c < l.ncols; ++c) {
      if (l.cols[c] - 10.0f <= x) *col = c;
    }
  }
  return hit;
}  // the game thread only

// `within`: a dialog of the movie's own that is open (its lists only), or 0.
void MenuTaps(PPCContext& ctx, uint8_t* base, uint32_t root, uint32_t within = 0) {
  const auto now = Clock::now();
  MenuList lists[8];
  int count = -1;  // looked up when needed
  if (g_goal.root == root && now >= g_goal.next) {
    count = MenuLists(base, root, lists, int(std::size(lists)), within);
    const MenuList* l = nullptr;
    for (int i = 0; i < count; ++i) {
      if (lists[i].sprite == g_goal.sprite) l = &lists[i];
    }
    // Where its cursor is: the row's y, and a grid's column (as one number).
    const float at = l ? l->rows[l->cursor] + 10000.0f * l->col : -1.0f;
    const float goal = g_goal.y + 10000.0f * g_goal.col;
    if (l) g_goal.missing = {};
    if (!l && now <= g_goal.until &&
        (g_goal.missing == Clock::time_point{} || now < g_goal.missing + std::chrono::milliseconds(800))) {
      // Gone for a moment (a cursor between rows isn't on one): look again.
      if (g_goal.missing == Clock::time_point{}) g_goal.missing = now;
      g_goal.next = now + std::chrono::milliseconds(60);
    } else if (now > g_goal.until || !l) {
      REXLOG_DEBUG("Menu taps: {} the row at {:.0f}", l ? "gave up on" : "lost", g_goal.y);
      g_goal = {};
    } else if (at != g_goal.last_cursor) {
      g_goal.last_cursor = at;  // moved since the last look: let it settle
      g_goal.pressed_from = -1.0f;
      g_goal.next = now + std::chrono::milliseconds(60);
    } else if (at == g_goal.pressed_from && now > g_goal.pressed_at + std::chrono::milliseconds(600) &&
               g_goal.unmoved++ < 1) {
      g_goal.pressed_from = -1.0f;  // once more: a menu still opening may miss one
    } else if (at == g_goal.pressed_from && now > g_goal.pressed_at + std::chrono::milliseconds(600)) {
      // The presses didn't move it: the list doesn't have the pad.
      REXLOG_DEBUG("Menu taps: the cursor doesn't move; left at {:.0f}", at);
      g_goal = {};
    } else if (at == g_goal.pressed_from) {
      g_goal.next = now + std::chrono::milliseconds(60);
    } else if (std::fabs(at - goal) < 1.0f) {
      if (g_goal.press_a) input::PressTouchControl(input::kPadA);
      const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::seconds(4) - (g_goal.until - now));
      REXLOG_DEBUG("Menu taps: on the row at {:.0f} after {} presses, {} ms{}", g_goal.y, g_goal.presses,
                   took.count(), g_goal.press_a ? ": A" : "");
      g_goal = {};
    } else if (++g_goal.presses > 32) {
      g_goal = {};
    } else if (l->col != g_goal.col) {
      const int steps = std::abs(g_goal.col - l->col);
      PressKeys(ctx, base, root, l->col < g_goal.col ? kKeyRight : kKeyLeft, steps);
      g_goal.presses += steps - 1;
      REXLOG_DEBUG("Menu taps: {} from column {} to {}", l->col < g_goal.col ? "right" : "left", l->col,
                   g_goal.col);
      g_goal.pressed_from = at;
      g_goal.pressed_at = now;
      g_goal.next = now + std::chrono::milliseconds(60);
    } else {
      // All the rows to go at once, then a look: any the menu missed are
      // pressed again.
      const float row_y = l->rows[l->cursor];
      int target = l->cursor;
      for (int r = 0; r < l->count; ++r) {
        if (std::fabs(l->rows[r] - g_goal.y) < std::fabs(l->rows[target] - g_goal.y)) target = r;
      }
      const int steps = std::max(1, std::abs(target - l->cursor));
      PressKeys(ctx, base, root, row_y < g_goal.y ? kKeyDown : kKeyUp, steps);
      g_goal.presses += steps - 1;
      REXLOG_DEBUG("Menu taps: {} from {:.0f} to {:.0f} ({} rows)", row_y < g_goal.y ? "down" : "up", row_y,
                   g_goal.y, steps);
      g_goal.pressed_from = at;
      g_goal.pressed_at = now;
      g_goal.next = now + std::chrono::milliseconds(60);
    }
  }
  Tap tap;
  {
    std::lock_guard lock(g_mutex);
    tap = g_tap;
  }
  const float width = float(Load32(base, root + 64)), height = float(Load32(base, root + 68));
  if (!tap.pending || !(width > 0.0f && height > 0.0f)) return;
  // A tap waits for a tap's goal; a hover moves on (a later hover or tap
  // takes over its goal).
  if (g_goal.root && g_goal.press_a) return;
  // The tap in stage pixels, as Scaleform maps the mouse (HandleEvent).
  const float x = tap.x * width * LoadF(base, root + 120) + LoadF(base, root + 128);
  const float y = tap.y * height * LoadF(base, root + 124) + LoadF(base, root + 132);
  if (tap.press_a) {
    const int prompt = PromptAt(base, root, x, y);
    if (prompt != -1) {
      {
        std::lock_guard lock(g_mutex);
        if (g_tap.at == tap.at) g_tap.pending = false;
      }
      if (prompt >= 0) input::PressTouchControl(prompt);
      return;
    }
  }
  switch (ScriptTap(ctx, base, root, tap, x, y)) {
    case Scripted::kNo: break;
    case Scripted::kWait: return;
    case Scripted::kTaken: {
      std::lock_guard lock(g_mutex);
      if (g_tap.at == tap.at) g_tap.pending = false;
      return;
    }
  }
  if (count < 0) count = MenuLists(base, root, lists, int(std::size(lists)), within);
  int row = 0, col = 0;
  const MenuList* hit = RowAt(lists, count, x, y, &row, &col);
  // A hover while no list is found (a cursor between rows isn't on one):
  // look again for a moment; the mouse may rest there.
  if (!hit && !tap.press_a && !count && now < tap.at + std::chrono::milliseconds(500)) return;
  if (!hit && tap.press_a) {
    REXLOG_DEBUG("Menu taps: {} at {:.0f},{:.0f}: none of its {} lists", ScaleformMovieName(base, root),
                 x, y, count);
    return;  // UnclaimedTap presses A
  }
  {
    std::lock_guard lock(g_mutex);
    if (g_tap.at == tap.at) g_tap.pending = false;
  }
  if (!hit) return;  // a hover off the lists
  if (!tap.press_a) {
    // A hover: only when it changes the row (it is posted as the mouse moves).
    if (g_goal.root == root && g_goal.sprite == hit->sprite && g_goal.y == hit->rows[row] &&
        g_goal.col == col) {
      return;
    }
    if (!g_goal.root && hit->cursor == row && hit->col == col) return;
    const Goal old = g_goal;
    // (The cursor's row as just found: settled, so the presses start now.)
    const float cursor = hit->cursor >= 0 ? hit->rows[hit->cursor] + 10000.0f * hit->col : -1.0f;
    g_goal = {root, hit->sprite, hit->rows[row], col, 0, old.root ? old.last_cursor : cursor, now,
              now + std::chrono::seconds(4)};
    g_goal.press_a = false;
    if (old.root == root) {
      // Taking over a goal: its last press may not have moved the cursor yet
      // (the mouse sweeping across rows); wait for it, not press again.
      g_goal.next = std::max(now, old.next);
      g_goal.pressed_from = old.pressed_from;
      g_goal.pressed_at = old.pressed_at;
    }
    return;
  }
  REXLOG_DEBUG("Menu taps: {} row {} of {} at {:.0f},{:.0f} (cursor on {}, rows {:.0f} apart){}",
               ScaleformMovieName(base, root), row, hit->count, hit->cols[col], hit->rows[row], hit->cursor,
               hit->gap,
               hit->ncols > 1 ? fmt::format(", column {} of {} (cursor in {})", col, hit->ncols, hit->col) : "");
  const float cursor = hit->cursor >= 0 ? hit->rows[hit->cursor] + 10000.0f * hit->col : -1.0f;
  g_goal = {root, hit->sprite, hit->rows[row], col, 0, cursor, now, now + std::chrono::seconds(4)};
}

// A tap no menu's list took: A, as before.
// The game's dialog (BCDialog, in the Common movie: "Load successful.",
// "Start the game on EASY?", ...) is open: a band across the middle of the
// stage, edged by two lines above and below it at the stage's left, shut to
// 1% of its height when closed. While open it has the pad, not the menu under it.
std::atomic<int64_t> g_dialog_seen{0};

// The open dialog (the band's parent: its words and choices are beside the
// band), or 0. (The pause menu has dialogs of its own.)
uint32_t OpenDialog(uint8_t* base, uint32_t root) {
  const uint32_t levels = Load32(base, root + 36);
  if (!ScaleformReadable(levels, 8)) return 0;
  static Element all[1024];  // the game thread only
  const int n = Elements(base, Load32(base, levels + 4), Place{}, 0, all, 0, int(std::size(all)));
  for (int i = 0; i < n; ++i) {
    if (std::fabs(all[i].x - 640.0f) > 2.0f || std::fabs(all[i].y - 360.0f) > 2.0f) continue;
    if (std::fabs(all[i].scale_y) < 0.5f) continue;
    // The edges: at the stage's left, mirrored about the middle.
    float edges[8];
    int count = 0;
    for (int j = i + 1; j < n && all[j].depth > all[i].depth && count < 8; ++j) {
      if (all[j].parent != all[i].ch) continue;
      const float x = LoadF(base, all[j].ch + 76) / 20, y = LoadF(base, all[j].ch + 88) / 20;
      if (std::fabs(x + 640.0f) < 2.0f && std::fabs(y) > 40.0f) edges[count++] = y;
    }
    for (int a = 0; a < count; ++a) {
      for (int b = 0; b < count; ++b) {
        if (edges[a] < 0.0f && std::fabs(edges[a] + edges[b]) < 2.0f) return all[i].parent;
      }
    }
  }
  return 0;
}
bool DialogOpen(uint8_t* base, uint32_t root) { return OpenDialog(base, root) != 0; }

bool DialogRecent() {
  return Now() - g_dialog_seen.load(std::memory_order_relaxed) <
         std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(200)).count();
}

void UnclaimedTap() {
  std::lock_guard lock(g_mutex);
  // (Long enough for a menu still fading in to take it.)
  if (g_tap.pending && Clock::now() - g_tap.at > std::chrono::milliseconds(250)) {
    g_tap.pending = false;
    if (g_tap.press_a) input::PressTouchControl(input::kPadA);
  }
}

// Debug (ASURA_MENU_DUMP=<movie name>): the movie's elements, logged once
// whole and then as they change: to find a menu's items and cursor.
const char* DumpMovie() {
  static const char* name = std::getenv("ASURA_MENU_DUMP");
  return name && *name ? name : nullptr;
}
// An instance name: a GASString (a pointer to a node whose first word points
// to the text) in the element, if any looks like one.
std::string InstanceName(uint8_t* base, uint32_t ch) {
  for (uint32_t off = 0; off < 512; off += 4) {
    const uint32_t node = Load32(base, ch + off);
    if (!ScaleformReadable(node, 8)) continue;
    const uint32_t text = Load32(base, node);
    if (!ScaleformReadable(text, 24)) continue;
    std::string out;
    for (uint32_t i = 0; i < 24; ++i) {
      const char c = char(base[text + i]);
      if (!c) break;
      if (!std::isalnum(uint8_t(c)) && c != '_') { out.clear(); break; }
      out += c;
    }
    if (out.rfind("mc", 0) == 0 || out.rfind("txt", 0) == 0 || out.rfind("instance", 0) == 0) {
      return out;
    }
  }
  return {};
}
void DumpTree(uint8_t* base, uint32_t sprite, const std::string& path, int level, const Place& at,
              std::map<std::string, std::string>& out) {
  if (!ScaleformReadable(sprite, 204)) return;
  const uint32_t list = Load32(base, sprite + 196), n = Load32(base, sprite + 200);
  if (!n || n > 256 || !ScaleformReadable(list, n * 4)) return;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t ch = Load32(base, list + i * 4);
    if (!ScaleformReadable(ch, 512) || Load32(base, ch + 32) != sprite) continue;
    const std::string here = path + "/" + std::to_string(i);
    const uint32_t kids = Load32(base, ch + 200);
    const Place p = at.Then(base, ch);
    out[here] = fmt::format("{} at {:.0f},{:.0f} (stage {:.0f},{:.0f}) scale {:.2f},{:.2f} {} alpha {:.2f} kids {}",
                            InstanceName(base, ch), LoadF(base, ch + 76) / 20,
                            LoadF(base, ch + 88) / 20, p.tx, p.ty, LoadF(base, ch + 68),
                            LoadF(base, ch + 84), Shown(base, ch) ? "shown" : "hidden",
                            LoadF(base, ch + 60), kids < 4096 ? kids : 0);
    if (level < 5 && kids && kids < 64) DumpTree(base, ch, here, level + 1, p, out);
  }
}
void DumpMenu(uint8_t* base, uint32_t root, const std::string& name) {
  static std::map<std::string, std::string> last;
  static int frames = 0;
  if (++frames % 15) return;
  const uint32_t levels = Load32(base, root + 36);
  if (!ScaleformReadable(levels, 8)) return;
  std::map<std::string, std::string> now;
  DumpTree(base, Load32(base, levels + 4), "", 0, Place{}, now);
  for (const auto& [path, text] : now) {
    auto it = last.find(path);
    if (it == last.end() || it->second != text) REXLOG_INFO("Menu dump {} {} {}", name, path, text);
  }
  last = std::move(now);
}

}  // namespace

void PostMenuPointer(PointerAction action, int x, int y, int width, int height) {
  if (width <= 0 || height <= 0) return;
  double px, py;
  PictureFromWindow(x, y, width, height, &px, &py);
  PostPicturePointer(action, px, py);
}

void PostMenuTap(int x, int y, int width, int height) {
  if (width <= 0 || height <= 0) return;
  double px, py;
  PictureFromWindow(x, y, width, height, &px, &py);
  std::lock_guard lock(g_mutex);
  g_tap = {true, float(px), float(py), Clock::now(), true};
}

void PostMenuHover(int x, int y, int width, int height) {
  if (width <= 0 || height <= 0) return;
  double px, py;
  PictureFromWindow(x, y, width, height, &px, &py);
  std::lock_guard lock(g_mutex);
  if (g_tap.pending && g_tap.press_a) return;  // a tap waiting: it goes first
  g_tap = {true, float(px), float(py), Clock::now(), false};
}

void PostMenuWheel(int steps) {
  std::lock_guard lock(g_mutex);
  g_wheel += steps;
  g_wheel_at = Clock::now();
}

void PostMenuBack() {
  std::lock_guard lock(g_mutex);
  g_back = Clock::now();
}

void PostPicturePointer(PointerAction action, double px, double py) {
  if (action == PointerAction::kDown && (px < 0.0 || px > 1.0 || py < 0.0 || py > 1.0)) return;
  std::lock_guard lock(g_mutex);
  Pointer& p = g_queue[g_next % std::size(g_queue)];
  p.seq = g_next++;
  p.action = action;
  p.x = float(std::clamp(px, 0.0, 1.0));
  p.y = float(std::clamp(py, 0.0, 1.0));
  p.at = Clock::now();
}

bool MenuOnScreen() {
  const int64_t at = g_menu_seen.load(std::memory_order_relaxed);
  return at && Now() - at <
                   std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(500)).count();
}

bool ControlsPageShown() {
  const int64_t at = g_controls_seen.load(std::memory_order_relaxed);
  return at && Now() - at <
                   std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(250)).count();
}

}  // namespace asura::game

// GFxMovieRoot::Advance(root r3, delta f1, catch-up frames r4).
extern "C" void __imp__sub_82A86F50(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82A86F50) {
  using namespace asura::game;
  const uint32_t root = ctx.r3.u32;
  if (ScaleformReadable(root, 160)) {
    const std::string name = ScaleformMovieName(base, root);
    if (name == "Common" &&
        (DialogOpen(base, root) || GfxScript(ctx, base, root).Truthy("_root.mcInst_CmnDialog.tl_opend"))) {
      g_dialog_seen = Now();
      g_menu_seen = Now();
      ScriptBack(ctx, base, root);
      MenuWheel(ctx, base, root);
      MenuTaps(ctx, base, root);  // its own choices (Yes / No)
    } else if (MenuMovie(name)) {
      g_menu_seen = Now();
      if (!DialogRecent()) {
        ScriptBack(ctx, base, root);
        MenuWheel(ctx, base, root);
        MenuTaps(ctx, base, root, OpenDialog(base, root));
      }
    }
    if (name == "Buttons") QtePromptStyle(ctx, base, root);
    UnclaimedTap();
    if (DumpMovie() && name == DumpMovie()) DumpMenu(base, root, name);
    Deliver(ctx, base, root);
  }
  __imp__sub_82A86F50(ctx, base);
}


