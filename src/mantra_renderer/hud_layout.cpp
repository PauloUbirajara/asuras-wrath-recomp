#include "hud_layout.h"

#include <algorithm>
#include <atomic>

#include "mantra_log.h"

namespace mantra {
namespace {

std::atomic<float> g_scale_x{1.0f}, g_scale_y{1.0f};
std::atomic<int> g_movie_sides{0};  // mantra_set_movie_sides
std::atomic<int> g_eyecatch_frames{0};  // frames an eyecatch is still taken as shown

}  // namespace

bool HudLayout::Active() {
  return g_scale_x.load(std::memory_order_relaxed) != 1.0f ||
         g_scale_y.load(std::memory_order_relaxed) != 1.0f;
}

bool HudLayout::MoviePlaying() { return MovieOnScreen(); }

bool HudLayout::EyecatchBlurred() {
  return g_eyecatch_frames.load(std::memory_order_relaxed) > 0 &&
         g_movie_sides.load(std::memory_order_relaxed) == 3;
}

void HudLayout::EndFrame() {
  frame_placed_ = snapshot_due_ = false;
  eyecatch_blurred_ = false;
  int frames = g_eyecatch_frames.load(std::memory_order_relaxed);
  while (frames > 0 && !g_eyecatch_frames.compare_exchange_weak(frames, frames - 1)) {
  }
}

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
    const int sides = g_movie_sides.load(std::memory_order_relaxed);
    const float bars = MovieZoom() ? MovieBars(texture_size, texture) : 0.0f;
    if (sides == 1) {
      // Enlarged until it fills the window: cropped (its own bars first).
      const float zoom = std::max(1.0f / sx, 1.0f / sy);
      t.sx = sx * zoom;
      t.sy = sy * zoom;
    } else if (sides == 2) {
      // Stretched over the window; its own bars stretched away.
      t.sx = 1.0f;
      t.sy = bars > 0.0f ? 1.0f / (1.0f - 2.0f * bars) : 1.0f;
    } else {
      // Its own bars zoomed away, the picture no wider (taller) than the window.
      const float zoom = bars > 0.0f ? std::min(1.0f / (1.0f - 2.0f * bars), 1.0f / sx) : 1.0f;
      t.sx = sx * zoom;
      t.sy = sy * zoom;
    }
    t.ox = width * 0.5f * (1.0f - t.sx);
    t.oy = height * 0.5f * (1.0f - t.sy);
    frame_t_ = t;
    frame_placed_ = true;
    band_[0] = std::max(0.0f, t.ox);
    band_[1] = std::max(0.0f, t.oy);
    band_[2] = std::min(width, width - t.ox);
    band_[3] = std::min(height, height - t.oy);
    // Uncovered sides: black first; blurred over once the frame is drawn.
    side_clear_ = band_[0] > 0.5f || band_[1] > 0.5f;
    snapshot_due_ = side_clear_ && sides == 3;
    // The blur's picture: the frame enlarged until it covers the window.
    blur_scale_ = std::min(1.0f, std::min(t.sx, t.sy));
    return t;
  }
  // An eyecatch's art (Scaleform placed it, scaleform_layout.cpp): its
  // sides blurred from it, the bars baked in its top and bottom left out.
  if (EyecatchBlurred() && !eyecatch_blurred_ && textured && !resolved &&
      texture_size == (1280u << 16 | 720u) && h >= height * 0.9f && w < width * 0.99f) {
    constexpr float kArt = 608.0f / 720.0f;
    const float cy = (bounds[1] + bounds[3]) * 0.5f, half = h * 0.5f * kArt;
    band_[0] = std::max(0.0f, bounds[0]);
    band_[1] = std::max(0.0f, cy - half);
    band_[2] = std::min(width, bounds[2]);
    band_[3] = std::min(height, cy + half);
    blur_scale_ = std::min({1.0f, (band_[2] - band_[0]) / width, (band_[3] - band_[1]) / height});
    snapshot_due_ = band_[0] > 0.5f;
    eyecatch_blurred_ = true;  // once a frame: its logo and captions come after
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

void mantra_show_eyecatch() { mantra::g_eyecatch_frames.store(3, std::memory_order_relaxed); }

void mantra_set_movie_sides(int sides) {
  sides = std::clamp(sides, 0, 3);
  if (mantra::g_movie_sides.exchange(sides) != sides) {
    static const char* const kNames[] = {"black", "filled", "stretched", "blurred"};
    MANTRA_INFO("widescreen: movie sides {}", kNames[sides]);
  }
}

void mantra_set_widescreen(double scale_x, double scale_y) {
  const float sx = float(std::clamp(scale_x, 0.1, 1.0)), sy = float(std::clamp(scale_y, 0.1, 1.0));
  bool changed = mantra::g_scale_x.exchange(sx) != sx;
  changed |= mantra::g_scale_y.exchange(sy) != sy;
  if (changed) MANTRA_INFO("widescreen: picture x {:.4f} y {:.4f}", sx, sy);
}
