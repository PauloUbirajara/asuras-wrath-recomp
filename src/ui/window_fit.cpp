#include "ui/window_fit.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <rex/logging.h>

namespace asura::ui {
namespace {

void FitWindow(SDL_Window* window) {
  if (SDL_GetWindowFlags(window) &
      (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) {
    return;
  }
  const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
  SDL_Rect usable{};
  if (!display || !SDL_GetDisplayUsableBounds(display, &usable) || usable.w <= 0 ||
      usable.h <= 0) {
    return;
  }
  // The frame around the client area (title bar, borders). Unknown on some
  // window systems until the window manager decorated it: then a title bar's
  // worth at the display's scale, so the guess errs toward fitting.
  int top = 0, left = 0, bottom = 0, right = 0;
  if (!SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right)) {
    const float scale = std::max(SDL_GetDisplayContentScale(display), 1.0f);
    top = int(std::lround(32 * scale));
    left = right = bottom = int(std::lround(8 * scale));
  }
  const int room_w = usable.w - left - right;
  const int room_h = usable.h - top - bottom;
  if (room_w <= 0 || room_h <= 0) return;

  int w = 0, h = 0, x = 0, y = 0;
  if (!SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0) return;
  SDL_GetWindowPosition(window, &x, &y);

  int new_w = w, new_h = h;
  if (w > room_w || h > room_h) {
    const double k = std::min(double(room_w) / w, double(room_h) / h);
    new_w = std::max(1, int(std::floor(w * k)));
    new_h = std::max(1, int(std::floor(h * k)));
  }
  // Inside the usable area (the frame too); centered when it had to shrink.
  int new_x = x, new_y = y;
  // Wayland: windows can't place themselves (positions read back as junk).
  const char* driver = SDL_GetCurrentVideoDriver();
  const bool placeable = !driver || std::strcmp(driver, "wayland") != 0;
  if (!placeable) {
    // Size only.
  } else if (new_w != w || new_h != h) {
    new_x = usable.x + left + (room_w - new_w) / 2;
    new_y = usable.y + top + (room_h - new_h) / 2;
  } else {
    new_x = std::clamp(x, usable.x + left, usable.x + left + room_w - new_w);
    new_y = std::clamp(y, usable.y + top, usable.y + top + room_h - new_h);
  }
  if (new_w == w && new_h == h && new_x == x && new_y == y) return;
  REXLOG_INFO("Window {}x{} at {},{} does not fit the screen's {}x{} work area: {}x{} at {},{}",
              w, h, x, y, usable.w, usable.h, new_w, new_h, new_x, new_y);
  if (new_w != w || new_h != h) SDL_SetWindowSize(window, new_w, new_h);
  if (placeable) SDL_SetWindowPosition(window, new_x, new_y);
}

}  // namespace

void FitWindowsOnScreen() {
#if !defined(__ANDROID__)
  int count = 0;
  if (SDL_Window** windows = SDL_GetWindows(&count)) {
    for (int i = 0; i < count; ++i) FitWindow(windows[i]);
    SDL_free(windows);
  }
#endif
}

}  // namespace asura::ui
