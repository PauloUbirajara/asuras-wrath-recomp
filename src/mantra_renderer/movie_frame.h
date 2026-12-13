#pragma once
// Movies' own black bars: letterboxed movies and eyecatches carry them in
// their frames (measured by game/bink_native.cpp: mantra_set_movie). With the
// cutscene bars removed (mantra_set_presentation's movie_zoom), the
// full-screen draw of a movie's frame is zoomed, through its viewport, until
// they are gone, as the aspect mode shows the 16:9 frame:
//   - fit (the whole frame, letterboxed): uniformly, the sides cut;
//   - fill (the frame cropped to the window's shape): only as far as that
//     crop doesn't already hide them;
//   - stretch: to the frame's height, distorted, nothing cut.
// The bars the game draws again over the movie (while its skip prompt shows)
// are zoomed with it, off screen; everything else stays as drawn.
// Also the window's shape, for trace pictures (PresentedSize).
#include <cstdint>

#include "memexport.h"
#include "render_scale.h"

namespace rex::graphics {
class RegisterFile;
class Shader;
}  // namespace rex::graphics
namespace rex::memory {
class Memory;
}

namespace mantra {

// An affine change of guest pixel coordinates: x' = x * sx + ox.
struct ViewTransform {
  float sx = 1.0f, ox = 0.0f, sy = 1.0f, oy = 0.0f;
  bool Identity() const { return sx == 1.0f && ox == 0.0f && sy == 1.0f && oy == 0.0f; }
};

// A draw's bounds in guest pixels of the target (x0, y0, x1, y1), from some
// of its vertices, the guest vertex shader run on the CPU (the SDK's ucode
// interpreter, as memexport does); false if the shader can't be run here.
// ndc_scale/offset, viewport offset/extent: as the host draw maps them.
bool DrawBounds(const rex::graphics::RegisterFile& regs, rex::memory::Memory& memory,
                const rex::graphics::Shader& vs, uint32_t index_count,
                const MemExportIndices* indices, const float ndc_scale[3],
                const float ndc_offset[3], const float viewport_offset[2],
                const float viewport_extent[2], float out[4]);

// mantra_set_presentation's aspect mode.
enum class Aspect { kFit = 0, kFill = 1, kStretch = 2, kWidescreen = 3 };
Aspect PresentAspect();
// The window's width / height (16:9 until known).
float WindowAspect();
// Whether movies' own bars are removed.
bool MovieZoom();

// The playing movie's bars (a fraction of its height, top and bottom) when a
// picture of `size` (width << 16 | height) is its frame; 0 otherwise.
// texture: the picture's (its first texture's base): one shown while the movie
// was decoding still is its frame once it pauses, as long as it stays on screen.
float MovieBars(uint32_t size, uint32_t texture = 0);
// Whether a picture of `size` (its first texture's base `texture`) is the
// playing (or paused, still shown) movie's frame, bars or not.
bool IsMovieFrame(uint32_t size, uint32_t texture);
// Whether a movie is decoding, or its paused frame still shown.
bool MovieOnScreen();

namespace movie_frame {
// A frame was presented (the presentation target resolved).
void FrameEnded();
// Whether a movie with bars to remove is playing (draws go through Place).
bool Active();
// The placement of a draw into the presentation target (`width` x `height`
// guest pixels) with `bounds`; identity for all but the movie's frame and
// the bars drawn over it. texture_size: its largest texture (width << 16 | height).
ViewTransform Place(const float bounds[4], float width, float height, bool textured,
                    uint32_t texture_size, uint32_t texture);
}  // namespace movie_frame

// The size a trace's picture of the `width` x `height` frame is written at:
// as the window shows it (stretched or widescreen: widened or heightened to
// the window's shape), else the frame's own.
void PresentedSize(uint32_t width, uint32_t height, uint32_t* out_width, uint32_t* out_height);

}  // namespace mantra
