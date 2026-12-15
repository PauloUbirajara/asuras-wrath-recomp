#include "hud_layout.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#include "mantra_log.h"

namespace mantra {
namespace {

std::atomic<float> g_scale_x{1.0f}, g_scale_y{1.0f};
std::atomic<int> g_movie_sides{0};  // mantra_set_movie_sides
std::atomic<int> g_eyecatch_frames{0};  // frames a framed picture is still taken as shown
std::atomic<float> g_eyecatch_bars{0.0f};
std::atomic<int> g_clip_frames{0};  // frames a framed picture is still taken as clipped
// Frames a menu's backdrop (the pause menu's, GAME OVER's: mantra_show_framed(-2))
// is still taken as shown: with sides not blurred, spread over the window.
std::atomic<int> g_backdrop_frames{0};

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

bool HudLayout::BackdropShown() {
  return g_backdrop_frames.load(std::memory_order_relaxed) > 0 &&
         g_movie_sides.load(std::memory_order_relaxed) != 3;
}

void HudLayout::EndFrame() {
  frame_placed_ = snapshot_due_ = false;
  eyecatch_blurred_ = picture_pending_ = card_seen_ = false;
  backdrop_placed_ = false;
  for (std::atomic<int>* counter : {&g_eyecatch_frames, &g_clip_frames, &g_backdrop_frames}) {
    int frames = counter->load(std::memory_order_relaxed);
    while (frames > 0 && !counter->compare_exchange_weak(frames, frames - 1)) {
    }
  }
}

bool HudLayout::ClipBand(float band[4]) const {
  if (!eyecatch_blurred_ || g_clip_frames.load(std::memory_order_relaxed) <= 0) return false;
  std::copy_n(band_, 4, band);
  return true;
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
    const float own_bars = MovieBars(texture_size, texture);
    const float bars = MovieZoom() ? own_bars : 0.0f;
    bars_kept_ = false;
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
    blur_scale_ = std::min(1.0f, std::min(t.sx, t.sy));
    if (bars > 0.0f && sides != 2) {
      // Its own bars still in the window (the zoom stops at its width: a
      // window taller than 16:9): left out of the picture, the sides' blur
      // drawn over them, as an eyecatch's.
      const float top = bounds[1] * t.sy + t.oy, frame_h = h * t.sy;
      band_[1] = std::max(band_[1], top + frame_h * bars);
      band_[3] = std::min(band_[3], top + frame_h * (1.0f - bars));
      blur_scale_ = std::min({1.0f, (band_[2] - band_[0]) / width, (band_[3] - band_[1]) / height});
    }
    if (!MovieZoom() && own_bars > 0.0f && sides != 1 && sides != 2) {
      // Its bars kept (cutscene bars on): they go across the whole window, not
      // only over the 16:9 picture. The sides beside its picture rows are
      // black or blurred; above and below them, black (hud_layout.h BarsKept).
      const float top = bounds[1] * t.sy + t.oy, frame_h = h * t.sy;
      band_[1] = std::max(band_[1], top + frame_h * own_bars);
      band_[3] = std::min(band_[3], top + frame_h * (1.0f - own_bars));
      blur_scale_ = std::min({1.0f, (band_[2] - band_[0]) / width, (band_[3] - band_[1]) / height});
      bars_kept_ = true;
    }
    // Uncovered sides: black first; blurred over once the frame is drawn.
    side_clear_ = band_[0] > 0.5f || band_[1] > 0.5f;
    snapshot_due_ = side_clear_ && sides == 3;
    return t;
  }
  // A framed picture (an eyecatch's art, the results' background; Scaleform
  // placed it, scaleform_layout.cpp): the first one drawn this frame, its
  // sides blurred from it, the bars baked in its top and bottom left out.
  // Drawn again at once in the same place (an eyecatch: the next one under
  // the one shown), the snapshot waits for the last of them.
  // Sides left and right (a wide window), or above and below (a tall one).
  const bool picture = EyecatchBlurred() && textured && !resolved &&
                       ((h >= height * 0.9f && w < width * 0.99f) ||
                        (w >= width * 0.9f && h < height * 0.99f));
  // A menu's backdrop over a paused game (its art drawn across the stage,
  // the sides otherwise black): black, filled or stretched sides spread it
  // over the window, and the dark overlays drawn over it with it.
  // After the first, only draws covering the backdrop's own area follow it:
  // a dialog's panel band across the stage (a confirmation over the pause
  // menu) stays as drawn.
  const bool covers_backdrop = !backdrop_placed_ ||
                               (w >= (band_[2] - band_[0]) * 0.95f && h >= (band_[3] - band_[1]) * 0.95f);
  const bool backdrop = BackdropShown() && !resolved && covers_backdrop &&
                        ((h >= height * 0.9f && w < width * 0.99f && w >= width * 0.1f) ||
                         (w >= width * 0.9f && h < height * 0.99f && h >= height * 0.1f));
  if (backdrop && (textured || backdrop_placed_)) {
    if (!backdrop_placed_) {
      band_[0] = std::max(0.0f, bounds[0]);
      band_[1] = std::max(0.0f, bounds[1]);
      band_[2] = std::min(width, bounds[2]);
      band_[3] = std::min(height, bounds[3]);
      backdrop_placed_ = true;
    }
    if (w < width * 0.99f) {
      t.sx = width / w;
      t.ox = -bounds[0] * t.sx;
    }
    if (h < height * 0.99f) {
      t.sy = height / h;
      t.oy = -bounds[1] * t.sy;
    }
    return t;
  }
  if (picture && picture_pending_) {
    bool same = true;
    for (int i = 0; i < 4; ++i) same &= std::abs(bounds[i] - picture_bounds_[i]) < 2.0f;
    if (same) {
      drew_picture_ = true;
      return t;
    }
  }
  if (picture && !eyecatch_blurred_) {
    const float art = 1.0f - 2.0f * g_eyecatch_bars.load(std::memory_order_relaxed);
    const float cy = (bounds[1] + bounds[3]) * 0.5f, half = h * 0.5f * art;
    band_[0] = std::max(0.0f, bounds[0]);
    band_[1] = std::max(0.0f, cy - half);
    band_[2] = std::min(width, bounds[2]);
    band_[3] = std::min(height, cy + half);
    blur_scale_ = std::min({1.0f, (band_[2] - band_[0]) / width, (band_[3] - band_[1]) / height});
    snapshot_due_ = picture_pending_ = drew_picture_ = band_[0] > 0.5f || band_[1] > 0.5f;
    std::copy_n(bounds, 4, picture_bounds_);
    eyecatch_blurred_ = true;  // once a frame: its logo and captions come after
    return t;
  }
  // A dark overlay over the whole picture (untextured, the stage's size: an
  // eyecatch's, a dialog's over the title movie): over the sides as well.
  // Sides left and right (a wide window), or above and below (a tall one).
  // A movie's frame filled to the window (sides 1, 2) leaves no band beside
  // it: the overlay is then measured against the stage (16:9 of the window).
  const bool covers_band = w >= (band_[2] - band_[0]) * 0.95f && h >= (band_[3] - band_[1]) * 0.95f;
  const bool covers_stage = frame_placed_ &&
                            w >= width * g_scale_x.load(std::memory_order_relaxed) * 0.95f &&
                            h >= height * g_scale_y.load(std::memory_order_relaxed) * 0.95f;
  const bool short_x = (band_[0] > 0.5f || frame_placed_) && w < width * 0.99f && h >= height * 0.9f;
  const bool short_y = (band_[1] > 0.5f || frame_placed_) && h < height * 0.99f && w >= width * 0.9f;
  if ((eyecatch_blurred_ || frame_placed_) && !textured && (covers_band || covers_stage) &&
      (short_x || short_y)) {
    t.sx = width / w;
    t.ox = -bounds[0] * t.sx;
    if (h < height) {
      t.sy = height / h;
      t.oy = -bounds[1] * t.sy;
    }
    return t;
  }
  // The bars the game draws over the movie (untextured, across the width,
  // against the top or bottom).
  const bool at_top_bottom = bounds[1] <= height * 0.01f || bounds[3] >= height * 0.99f;
  if (frame_placed_ && !textured && wide && !tall && at_top_bottom) return frame_t_;
  return t;
}

bool HudLayout::NoteCard(const float bounds[4], float width, float height) {
  const float sx = g_scale_x.load(std::memory_order_relaxed);
  const float sy = g_scale_y.load(std::memory_order_relaxed);
  if (width <= 0.0f || height <= 0.0f || (sx >= 0.995f && sy >= 0.995f)) return false;
  const float w = bounds[2] - bounds[0], h = bounds[3] - bounds[1];
  const float cx = (bounds[0] + bounds[2]) * 0.5f, cy = (bounds[1] + bounds[3]) * 0.5f;
  // Centred, about as wide as the 16:9 view and at least as tall (in game a
  // card is a little bigger, tilted, slowly zooming: 1.05-1.08 of the view);
  // the whole target is no card (nothing beside it).
  const bool centred =
      std::abs(cx - width * 0.5f) < width * 0.04f && std::abs(cy - height * 0.5f) < height * 0.06f;
  const bool fits = w >= width * sx * 0.95f && w <= std::min(width * sx * 1.3f, width * 0.98f) &&
                    h >= height * sy * 0.95f;
  if (!centred || !fits) return false;
  card_band_[0] = std::max(0.0f, width * 0.5f * (1.0f - sx));
  card_band_[1] = std::max(0.0f, height * 0.5f * (1.0f - sy));
  card_band_[2] = std::min(width, width * 0.5f * (1.0f + sx));
  card_band_[3] = std::min(height, height * 0.5f * (1.0f + sy));
  card_size_[0] = width;
  card_size_[1] = height;
  if (!card_seen_) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) MANTRA_INFO("widescreen: a full-view card in the 3D, sides blurred");
  }
  card_seen_ = true;
  return true;
}

bool HudLayout::ArmCard() {
  if (!card_seen_) return false;
  std::copy_n(card_band_, 4, band_);
  blur_scale_ = std::min({1.0f, (band_[2] - band_[0]) / card_size_[0],
                          (band_[3] - band_[1]) / card_size_[1]});
  snapshot_due_ = true;
  return true;
}

bool HudLayout::TakeSideClear(float band[4]) {
  if (!side_clear_) return false;
  side_clear_ = false;
  std::copy_n(band_, 4, band);
  return true;
}

}  // namespace mantra

void mantra_show_framed(double bars) {
  mantra::g_eyecatch_bars.store(float(std::clamp(bars, 0.0, 0.4)), std::memory_order_relaxed);
  mantra::g_eyecatch_frames.store(3, std::memory_order_relaxed);
  mantra::g_clip_frames.store(bars < 0.0 && bars > -1.5 ? 3 : 0, std::memory_order_relaxed);
  mantra::g_backdrop_frames.store(bars <= -1.5 ? 3 : 0, std::memory_order_relaxed);
}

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
