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

int64_t Now() { return Clock::now().time_since_epoch().count(); }

bool MenuMovie(const std::string& name) {
  if (name.empty() || ScaleformHudMovie(name)) return false;
  return name.find("Menu") != std::string::npos || name.find("Option") != std::string::npos ||
         name.find("Collection") != std::string::npos || name.find("Save") != std::string::npos ||
         name.find("Dialog") != std::string::npos || name.find("Title") != std::string::npos;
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

struct Element {
  uint32_t ch = 0;
  uint32_t parent = 0;
  float x = 0, y = 0;  // stage pixels
  int depth = 0;
};

struct MenuList {
  uint32_t sprite = 0;
  float x = 0;
  float rows[32] = {};  // y of each shown row, top to bottom
  int count = 0;
  float gap = 0;        // the smallest gap between rows
  int cursor = -1;      // the row its cursor is on
  int top = 0;          // its element at the movie's top level (its place in `tops`)
};

// The shown elements of a movie (to a few levels), with their places.
int Elements(uint8_t* base, uint32_t sprite, const Place& at, int level, Element* out, int n,
             int capacity) {
  uint32_t kids[128];
  const int count = Children(base, sprite, kids, int(std::size(kids)));
  for (int i = 0; i < count && n < capacity; ++i) {
    if (!Shown(base, kids[i])) continue;
    const Place p = at.Then(base, kids[i]);
    out[n++] = {kids[i], sprite, p.tx, p.ty, level};
    if (level < 6) n = Elements(base, kids[i], p, level + 1, out, n, capacity);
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

// The movie's shown top-level elements, drawn in this order: what covers a
// list (a dialog over the menu).
struct Tops {
  uint32_t ch[64] = {};
  int count = 0;
};

// The lists of a movie that have a cursor (up to `capacity`).
int MenuLists(uint8_t* base, uint32_t root, MenuList* out, int capacity, Tops* tops) {
  tops->count = 0;
  const uint32_t levels = Load32(base, root + 36);
  if (!ScaleformReadable(levels, 8)) return 0;
  static Element all[1024];  // the game thread only
  const int n = Elements(base, Load32(base, levels + 4), Place{}, 0, all, 0, int(std::size(all)));
  for (int i = 0; i < n && tops->count < int(std::size(tops->ch)); ++i) {
    if (all[i].depth == 0) tops->ch[tops->count++] = all[i].ch;
  }
  int found = 0;
  for (int i = 0; i < n && found < capacity; ++i) {
    // Shown children (with children of their own) at one x, two or more.
    MenuList l;
    l.sprite = all[i].ch;
    for (int j = i + 1; j < n && l.count < int(std::size(l.rows)); ++j) {
      if (all[j].parent != l.sprite || !Load32(base, all[j].ch + 200)) continue;
      if (l.count == 0) l.x = all[j].x;
      if (std::fabs(all[j].x - l.x) > 2.0f) {
        l.count = 0;
        break;
      }
      l.rows[l.count++] = all[j].y;
    }
    if (l.count < 2) continue;
    std::sort(l.rows, l.rows + l.count);
    l.gap = 1e9f;
    for (int r = 1; r < l.count; ++r) l.gap = std::min(l.gap, l.rows[r] - l.rows[r - 1]);
    if (l.gap < 12.0f || l.gap > 120.0f) continue;
    // Its cursor: a shown element with children, not in the list, on a row.
    for (int k = 0; k < n && l.cursor < 0; ++k) {
      if (!Load32(base, all[k].ch + 200) || std::fabs(all[k].x - l.x) > 2.0f) continue;
      if (Inside(all, n, all[k].ch, l.sprite) || Inside(all, n, l.sprite, all[k].ch)) continue;
      for (int r = 0; r < l.count; ++r) {
        if (std::fabs(all[k].y - l.rows[r]) < 3.0f) l.cursor = r;
      }
    }
    if (l.cursor < 0) continue;
    for (int t = 0; t < tops->count; ++t) {
      if (Inside(all, n, l.sprite, tops->ch[t])) l.top = t;
    }
    out[found++] = l;
  }
  return found;
}

// The row being gone to: Up/Down a step at a time until the cursor is on it.
struct Goal {
  uint32_t root = 0;
  uint32_t sprite = 0;
  float y = 0;          // the row (stage pixels)
  int presses = 0;
  float last_cursor = -1;  // the cursor's row y at the last look (it must settle)
  Clock::time_point next, until;
} g_goal;  // the game thread only

void MenuTaps(PPCContext& ctx, uint8_t* base, uint32_t root) {
  const auto now = Clock::now();
  MenuList lists[8];
  Tops tops;
  int count = -1;  // looked up when needed
  if (g_goal.root == root && now >= g_goal.next) {
    count = MenuLists(base, root, lists, int(std::size(lists)), &tops);
    const MenuList* l = nullptr;
    for (int i = 0; i < count; ++i) {
      if (lists[i].sprite == g_goal.sprite) l = &lists[i];
    }
    const float at = l ? l->rows[l->cursor] : -1.0f;
    if (now > g_goal.until || !l) {
      REXLOG_DEBUG("Menu taps: {} the row at {:.0f}", l ? "gave up on" : "lost", g_goal.y);
      g_goal = {};
    } else if (at != g_goal.last_cursor) {
      g_goal.last_cursor = at;  // moved since the last look: let it settle
      g_goal.next = now + std::chrono::milliseconds(60);
    } else if (std::fabs(at - g_goal.y) < 1.0f) {
      input::PressTouchControl(input::kPadA);
      REXLOG_DEBUG("Menu taps: on the row at {:.0f} after {} presses: A", g_goal.y, g_goal.presses);
      g_goal = {};
    } else if (++g_goal.presses > 16) {
      g_goal = {};
    } else {
      input::PressTouchControl(at < g_goal.y ? input::kPadDown : input::kPadUp);
      g_goal.next = now + std::chrono::milliseconds(220);
    }
  }
  Tap tap;
  {
    std::lock_guard lock(g_mutex);
    tap = g_tap;
  }
  const float width = float(Load32(base, root + 64)), height = float(Load32(base, root + 68));
  if (!tap.pending || g_goal.root || !(width > 0.0f && height > 0.0f)) return;
  // The tap in stage pixels, as Scaleform maps the mouse (HandleEvent).
  const float x = tap.x * width * LoadF(base, root + 120) + LoadF(base, root + 128);
  const float y = tap.y * height * LoadF(base, root + 124) + LoadF(base, root + 132);
  if (count < 0) count = MenuLists(base, root, lists, int(std::size(lists)), &tops);
  const MenuList* hit = nullptr;
  int row = 0;
  for (int i = 0; i < count; ++i) {
    const MenuList& l = lists[i];
    if (std::fabs(x - l.x) > 260.0f || y < l.rows[0] - l.gap / 2 ||
        y > l.rows[l.count - 1] + l.gap / 2) {
      continue;
    }
    if (hit && std::fabs(x - l.x) >= std::fabs(x - hit->x)) continue;
    // Something drawn over the list there (a dialog): not the list's tap.
    bool covered = false;
    for (int t = l.top + 1; t < tops.count && !covered; ++t) {
      float b[4];
      covered = ScaleformBounds(ctx, base, tops.ch[t], b) && x >= b[0] && x <= b[2] && y >= b[1] &&
                y <= b[3] && b[2] - b[0] > 300.0f;
      if (covered) {
        REXLOG_DEBUG("Menu taps: list {} covered by top {} {:08X} {:.0f},{:.0f}-{:.0f},{:.0f} "
                     "alpha {:.2f} flags {:08X}",
                     l.top, t, tops.ch[t], b[0], b[1], b[2], b[3], LoadF(base, tops.ch[t] + 108),
                     Load32(base, tops.ch[t] + 160));
      }
    }
    if (covered) continue;
    hit = &l;
    row = 0;
    for (int r = 1; r < l.count; ++r) {
      if (std::fabs(y - l.rows[r]) < std::fabs(y - l.rows[row])) row = r;
    }
  }
  if (!hit) {
    REXLOG_DEBUG("Menu taps: {} at {:.0f},{:.0f}: none of its {} lists", ScaleformMovieName(base, root),
                 x, y, count);
    return;
  }
  {
    std::lock_guard lock(g_mutex);
    g_tap.pending = false;
  }
  REXLOG_DEBUG("Menu taps: {} row {} of {} (cursor on {})", ScaleformMovieName(base, root), row,
               hit->count, hit->cursor);
  g_goal = {root, hit->sprite, hit->rows[row], 0, -1.0f, now, now + std::chrono::seconds(4)};
}

// A tap no menu's list took: A, as before.
void UnclaimedTap() {
  std::lock_guard lock(g_mutex);
  if (g_tap.pending && Clock::now() - g_tap.at > std::chrono::milliseconds(150)) {
    g_tap.pending = false;
    input::PressTouchControl(input::kPadA);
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
void DumpTree(uint8_t* base, uint32_t sprite, const std::string& path, int level,
              std::map<std::string, std::string>& out) {
  if (!ScaleformReadable(sprite, 204)) return;
  const uint32_t list = Load32(base, sprite + 196), n = Load32(base, sprite + 200);
  if (!n || n > 256 || !ScaleformReadable(list, n * 4)) return;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t ch = Load32(base, list + i * 4);
    if (!ScaleformReadable(ch, 512) || Load32(base, ch + 32) != sprite) continue;
    const std::string here = path + "/" + std::to_string(i);
    const uint32_t kids = Load32(base, ch + 200);
    out[here] = fmt::format("{} at {:.0f},{:.0f} scale {:.2f},{:.2f} vis {:02X} kids {}",
                            InstanceName(base, ch), LoadF(base, ch + 76) / 20,
                            LoadF(base, ch + 88) / 20, LoadF(base, ch + 68), LoadF(base, ch + 84),
                            base[ch + 0x60], kids < 4096 ? kids : 0);
    if (level < 4 && kids && kids < 64) DumpTree(base, ch, here, level + 1, out);
  }
}
void DumpMenu(uint8_t* base, uint32_t root, const std::string& name) {
  static std::map<std::string, std::string> last;
  static int frames = 0;
  if (++frames % 15) return;
  const uint32_t levels = Load32(base, root + 36);
  if (!ScaleformReadable(levels, 8)) return;
  std::map<std::string, std::string> now;
  DumpTree(base, Load32(base, levels + 4), "", 0, now);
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
  g_tap = {true, float(px), float(py), Clock::now()};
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

}  // namespace asura::game

// GFxMovieRoot::Advance(root r3, delta f1, catch-up frames r4).
extern "C" void __imp__sub_82A86F50(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82A86F50) {
  using namespace asura::game;
  const uint32_t root = ctx.r3.u32;
  if (ScaleformReadable(root, 160)) {
    const std::string name = ScaleformMovieName(base, root);
    if (MenuMovie(name)) {
      g_menu_seen = Now();
      MenuTaps(ctx, base, root);
    }
    UnclaimedTap();
    if (DumpMovie() && name == DumpMovie()) DumpMenu(base, root, name);
    Deliver(ctx, base, root);
  }
  __imp__sub_82A86F50(ctx, base);
}
