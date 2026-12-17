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
// draws over it go with it. Or, by mantra_set_movie_sides: enlarged to fill
// the window (cropped), stretched over it, or centred with its sides filled
// by the frame itself, blurred: right after the frame is drawn, before the
// captions over it, the target is copied and the sides drawn from the copy
// (NativeCommandProcessor::SnapshotScene). Fades and the cutscene bars stretch with the
// picture.
#include <algorithm>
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
  // ...or an eyecatch, with blurred sides (mantra_show_eyecatch).
  static bool EyecatchBlurred();
  // A menu's backdrop (pause, GAME OVER) to spread over the window: sides not blurred.
  static bool BackdropShown();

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

  // A movie's frame was just placed with blurred sides: true once (the next
  // draw, or the frame's end, takes the snapshot).
  bool SnapshotDue() {
    const bool due = snapshot_due_;
    snapshot_due_ = false;
    return due;
  }
  void SetSnapshotDue() { snapshot_due_ = true; }
  // A framed picture's snapshot waits while the same picture is drawn again
  // (an eyecatch draws the next one under the one shown): the draw about to
  // be placed is not to take it before Place says what it is.
  void BeginDraw() { drew_picture_ = false; }
  bool PicturePending() const { return picture_pending_; }
  // After Place: the pending picture's snapshot is due before this draw.
  bool PictureSnapshotNow() {
    if (!picture_pending_ || drew_picture_) return false;
    picture_pending_ = false;
    return SnapshotDue();
  }
  bool MovieFramePlaced() const { return frame_placed_; }
  // The frame's rectangle (guest pixels) and how much the sides' blur
  // enlarges it (the window over the frame), for SnapshotScene.
  void BlurBand(float band[4], float* scale) const {
    std::copy_n(band_, 4, band);
    *scale = blur_scale_;
  }

  // The movie's frame keeps its own black bars (cutscene bars on): the blur
  // goes only beside its picture rows (BlurBand's band[1]..band[3]); above
  // and below, the side clear's black stays, across the window.
  bool BarsKept() const { return frame_placed_ && bars_kept_; }

  // A framed picture whose movie is clipped (mantra_show_framed(-1)) was
  // placed this frame: what is drawn after it stays inside `band` (guest
  // pixels), off the blurred sides.
  bool ClipBand(float band[4]) const;

  // A picture the game draws in the 3D over the whole 16:9 view (a cut-in's
  // panels, the Lost Episodes' "to be continued": a textured card in front
  // of the camera), the widened view showing the world beside it: a draw
  // whose bounds (guest pixels of a `width` x `height` target) are the 16:9
  // band. True if it is one; the frame's picture then gets blurred sides.
  bool NoteCard(const float bounds[4], float width, float height);
  // A card was drawn this frame and the scene is now composited into the
  // presented target: its sides are to be blurred from it once this draw is
  // done, before the HUD over it (SnapshotDue).
  bool ArmCard();

  // The frame ended (the presentation target was resolved).
  void EndFrame();

 private:
  bool frame_placed_ = false;  // this frame: a movie's frame was placed
  bool bars_kept_ = false;     // ...with its own bars across the window (BarsKept)
  Transform frame_t_;
  bool side_clear_ = false;
  float band_[4] = {};
  bool snapshot_due_ = false;
  bool eyecatch_blurred_ = false;  // this frame: an eyecatch's art was placed
  bool backdrop_placed_ = false;  // this frame: a menu's backdrop spread over the window
  bool picture_pending_ = false;  // its snapshot waits for a different draw
  bool drew_picture_ = false;  // the draw being placed is that picture again
  float picture_bounds_[4] = {};
  float blur_scale_ = 1.0f;
  bool card_seen_ = false;  // this frame: a card filling the 16:9 band
  float card_band_[4] = {};
  float card_size_[2] = {};
};

}  // namespace mantra
