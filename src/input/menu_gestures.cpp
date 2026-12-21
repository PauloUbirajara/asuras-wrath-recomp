// Touch gestures on the game's menus (menu_gestures.h).
#include "menu_gestures.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include <rex/logging.h>

#include "../game/scaleform_pointer.h"
#include "pad_remap.h"

namespace asura::input {
namespace {

using Clock = std::chrono::steady_clock;

// A drag step: this share of the window's shorter side.
constexpr float kStep = 0.08f;
// A tap moves less than this share (and is shorter than the long press).
constexpr float kSlop = 0.03f;
constexpr auto kLongPress = std::chrono::milliseconds(500);

struct Finger {
  bool down = false;
  bool menu = false;    // a menu was up when it went down
  bool moved = false;   // beyond the slop: not a tap
  int steps = 0;        // d-pad presses so far
  float x0 = 0, y0 = 0;  // where it went down
  float ax = 0, ay = 0;  // the last step's place
  Clock::time_point at;
} g_finger;

}  // namespace

void MenuGesture(GestureAction action, float x, float y, int width, int height) {
  if (!TouchPadWanted() || width <= 0 || height <= 0) return;
  Finger& f = g_finger;
  const float unit = float(std::min(width, height));
  switch (action) {
    case GestureAction::kDown:
      f = {};
      f.down = true;
      f.menu = game::MenuOnScreen();
      f.x0 = f.ax = x;
      f.y0 = f.ay = y;
      f.at = Clock::now();
      return;
    case GestureAction::kMove: {
      if (!f.down || !f.menu) return;
      if (std::hypot(x - f.x0, y - f.y0) > kSlop * unit) f.moved = true;
      // A step along the drag's main axis: that direction, then the next
      // step counts from here.
      const float dx = x - f.ax, dy = y - f.ay;
      if (std::max(std::fabs(dx), std::fabs(dy)) < kStep * unit) return;
      const int control = std::fabs(dx) > std::fabs(dy) ? (dx > 0 ? kPadRight : kPadLeft)
                                                        : (dy > 0 ? kPadDown : kPadUp);
      PressTouchControl(control);
      ++f.steps;
      f.ax = x;
      f.ay = y;
      return;
    }
    case GestureAction::kUp: {
      if (!f.down) return;
      f.down = false;
      if (!f.menu || f.moved || f.steps) return;
      const bool held = Clock::now() - f.at >= kLongPress;
      if (held) {
        PressTouchControl(kPadB);
      } else {
        game::PostMenuTap(int(x), int(y), width, height);  // a row of it, or A
      }
      REXLOG_DEBUG("Menu gestures: {}", held ? "long press (B)" : "tap (A)");
      return;
    }
  }
}

}  // namespace asura::input
