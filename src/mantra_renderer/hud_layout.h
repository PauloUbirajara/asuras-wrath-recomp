#pragma once
// Widescreen 2D placement.
//
// With widescreen on, the game keeps drawing 1280x720 and the presenter
// stretches the picture over the window. The 3D view is widened to match
// (src/game/camera.h), and Scaleform draws its movies (the HUD, menus,
// captions) undistorted itself, their elements laid out on the wider stage
// (src/game/scaleform_layout.h). What is left here are the movies (Bink):
// a movie's frame is placed again through its viewport, centred and
// undistorted, its sides black; its own black bars zoomed away (with
// movie_zoom, movie_frame.h) as far as the window allows; the bars the game
// draws over it go with it. Fades and the cutscene bars stretch with the
// picture.
#include <cstdint>

#include "movie_frame.h"
#include "render_scale.h"

// mantra_set_widescreen (render_scale.h) sets the narrowing.

namespace mantra {

class HudLayout {
 public:
  // Whether widescreen is on.
  static bool Active();
  // ...and a movie is on screen (draws go through Place).
  static bool MoviePlaying();

  using Transform = ViewTransform;

  // Where a draw with these bounds goes, on a `width` x `height` target.
  // resolved: one of its textures is a resolved surface (the 3D picture, never
  // a movie's frame, though it may be the same size). texture_size: its largest texture (width << 16 | height); texture: the
  // first one's guest address.
  Transform Place(const float bounds[4], float width, float height, bool textured, bool resolved,
                  uint32_t texture_size, uint32_t texture);

  // For the draw just placed: the movie's frame, centred: the target's
  // rectangle outside `band` (guest pixels) is to be cleared to black first.
  bool TakeSideClear(float band[4]);

  // The frame ended (the presentation target was resolved).
  void EndFrame() { frame_placed_ = false; }

 private:
  bool frame_placed_ = false;  // this frame: a movie's frame was placed
  Transform frame_t_;
  bool side_clear_ = false;
  float band_[4] = {};
};

}  // namespace mantra
