#include "hud_layout.h"

#include <algorithm>
#include <atomic>

#include "mantra_log.h"

namespace mantra {
namespace {

std::atomic<float> g_scale_x{1.0f}, g_scale_y{1.0f};

}  // namespace

bool HudLayout::Active() {
  return g_scale_x.load(std::memory_order_relaxed) != 1.0f ||
         g_scale_y.load(std::memory_order_relaxed) != 1.0f;
}

bool HudLayout::MoviePlaying() { return MovieOnScreen(); }

HudLayout::Transform HudLayout::Place(const float bounds[4], float width, float height,
                                      bool textured, bool resolved, uint32_t texture_size,
                                      uint32_t texture) {
  Transform t;
  side_clear_ = false;
  if (width <= 0.0f || height <= 0.0f) return t;
  const float w = bounds[2] - bounds[0], h = bounds[3] - bounds[1];
  const bool wide = w >= width * 0.9f, tall = h >= height * 0.9f;
  if (textured && !resolved && wide && tall && IsMovieFrame(texture_size, texture)) {
    const float sx = g_scale_x.load(std::memory_order_relaxed);
    const float sy = g_scale_y.load(std::memory_order_relaxed);
    // Its own bars zoomed away, the picture no wider (taller) than the window.
    float zoom = 1.0f;
    if (MovieZoom()) {
      const float bars = MovieBars(texture_size, texture);
      if (bars > 0.0f) zoom = std::min(1.0f / (1.0f - 2.0f * bars), 1.0f / sx);
    }
    t.sx = sx * zoom;
    t.sy = sy * zoom;
    t.ox = width * 0.5f * (1.0f - t.sx);
    t.oy = height * 0.5f * (1.0f - t.sy);
    frame_t_ = t;
    frame_placed_ = true;
    band_[0] = std::max(0.0f, t.ox);
    band_[1] = std::max(0.0f, t.oy);
    band_[2] = std::min(width, width - t.ox);
    band_[3] = std::min(height, height - t.oy);
    side_clear_ = band_[0] > 0.5f || band_[1] > 0.5f;
    return t;
  }
  // The bars the game draws over the movie (untextured, across the width,
  // against the top or bottom).
  const bool at_top_bottom = bounds[1] <= height * 0.01f || bounds[3] >= height * 0.99f;
  if (frame_placed_ && !textured && wide && !tall && at_top_bottom) return frame_t_;
  return t;
}

bool HudLayout::TakeSideClear(float band[4]) {
  if (!side_clear_) return false;
  side_clear_ = false;
  std::copy_n(band_, 4, band);
  return true;
}

}  // namespace mantra

void mantra_set_widescreen(double scale_x, double scale_y) {
  const float sx = float(std::clamp(scale_x, 0.1, 1.0)), sy = float(std::clamp(scale_y, 0.1, 1.0));
  bool changed = mantra::g_scale_x.exchange(sx) != sx;
  changed |= mantra::g_scale_y.exchange(sy) != sy;
  if (changed) MANTRA_INFO("widescreen: picture x {:.4f} y {:.4f}", sx, sy);
}
