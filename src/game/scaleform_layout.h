#pragma once
// Widescreen Scaleform: the HUD, menus and captions laid out on a wider
// stage, element by element (scaleform_layout.cpp).
//
// With widescreen on, the game keeps drawing 1280x720 and the presenter
// stretches the picture over the window. Each full-screen movie is told a
// guest pixel's shape as shown, so Scaleform draws it undistorted, the
// stage's sides (or top and bottom, on a taller window) left visible. Its
// top-level elements are then moved, only while it is drawn:
//   - against a side of the 1280x720 stage (gauges, tips, prompts): to that
//     side of the HUD area, at the same distance from it;
//   - moving (a lock-on mark, a reticle over an enemy): where the 3D point
//     it follows now is on the wider screen;
//   - everything else (centred text, the gauge across the top, a menu):
//     kept in the middle.

#include <cstdint>
#include <string>

struct PPCContext;

namespace rex::memory {
class Memory;
}

namespace asura::game {
// The guest memory, for checking pointers before following them.
void SetScaleformMemory(rex::memory::Memory* memory);
// pixel_aspect: a guest pixel's shape as shown (width / height: the window's
// aspect over 16:9 when the picture is stretched over it; 1 = off).
// hud_area: the HUD area's aspect (width / height); 0 = the window's.
void SetScaleformLayout(double pixel_aspect, double hud_area);
// What fills the window around an eyecatch's art, as a movie's (launcher.cfg
// movie_sides: 0 black, 1 fill, 2 stretch, 3 blurred), and what tells the
// GPU plugin a framed picture is on screen (mantra_show_framed: an eyecatch,
// the results, "to be continued"; called each frame one is drawn with the
// black bars baked in its picture, or -1 to cut off what is drawn beyond the
// picture, for blurred sides).
void SetEyecatchSides(int sides, void (*show)(double bars));

// For scaleform_pointer.cpp: guest memory checks, a movie's name (its first
// level's; empty if unreadable), whether it's a HUD movie, and the guest
// pixel's shape as shown (1 = the picture is 16:9).
bool ScaleformReadable(uint32_t address, uint32_t size);
std::string ScaleformMovieName(uint8_t* base, uint32_t root);
// An element's bounds in its parent's space (pixels: x0, y0, x1, y1), by its
// own GetBounds (a guest call).
bool ScaleformBounds(PPCContext& ctx, uint8_t* base, uint32_t ch, float out[4]);
bool ScaleformHudMovie(const std::string& name);
double ScaleformPixelAspect();
}  // namespace asura::game
