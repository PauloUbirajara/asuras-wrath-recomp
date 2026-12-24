#pragma once
// mantra's internal resolution, settable while the game runs. mantra is a
// shared library the SDK loads at runtime, so the launcher calls this through
// the loaded library (RequestRenderScale in src/ui/launcher.cpp).

#include <cstdint>

#if defined(_WIN32)
#define MANTRA_EXPORT extern "C" __declspec(dllexport)
#else
#define MANTRA_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Host pixels per guest pixel (1.0 = the game's 1280x720), clamped to
// 0.05..4. Takes effect at the next frame.
MANTRA_EXPORT void mantra_set_render_scale(double factor);
inline constexpr const char* kMantraSetRenderScale = "mantra_set_render_scale";
// Width and height apart (render resolution width % x height %), each
// clamped to 0.05..4. Unequal ones need a shader cache from version 12 (with
// an older one the height follows the width).
MANTRA_EXPORT void mantra_set_render_scale_xy(double factor_x, double factor_y);
inline constexpr const char* kMantraSetRenderScaleXy = "mantra_set_render_scale_xy";

// Below 100% render scale, how the picture is enlarged to the game's
// resolution (upscale_pass.h Upscaler): 0 bilinear (the game's own), 1
// nearest, 2 sharp bilinear, 3 bicubic, 4 FSR 1, 5 SGSR, 6 NIS;
// sharpness 0 (off) to 1 (RCAS after FSR 1's upscale, or NIS's own sharpening).
MANTRA_EXPORT void mantra_set_upscaler(int mode, double sharpness);
inline constexpr const char* kMantraSetUpscaler = "mantra_set_upscaler";

// The game window's size in pixels, as it changes: the chosen upscaler
// enlarges the frame to it (upscale_pass.h WindowTarget).
MANTRA_EXPORT void mantra_set_window_size(uint32_t width, uint32_t height);
inline constexpr const char* kMantraSetWindowSize = "mantra_set_window_size";

// Whether a frame at `render_scale` (1.0 = the game's resolution; for 1.0 or
// more: below, the frame stays native with the sharp HUD) would be
// enlarged to the window by the upscaler (WindowTarget): 1 yes, 0 no (the
// window isn't larger), -1 unknown (nothing presented yet). From the last
// presented frame's real size (wider than 1280 in widescreen).
MANTRA_EXPORT int mantra_frame_enlarges(double render_scale);
inline constexpr const char* kMantraFrameEnlarges = "mantra_frame_enlarges";
// As mantra_frame_enlarges, the width and height scales apart.
MANTRA_EXPORT int mantra_frame_enlarges_xy(double scale_x, double scale_y);
inline constexpr const char* kMantraFrameEnlargesXy = "mantra_frame_enlarges_xy";

// Integer scaling: the presented frame enlarged to the window by whole
// multiples only (2x, 3x...), centered with black around, each source pixel
// a sharp block (the upscaler is then not used). 0 off, 1 on. Takes effect
// at the next frame.
MANTRA_EXPORT void mantra_set_integer_scaling(int on);
inline constexpr const char* kMantraSetIntegerScaling = "mantra_set_integer_scaling";

// FXAA on the presented frame, any render scale (upscale_pass.h): 0 off, 1 on.
MANTRA_EXPORT void mantra_set_fxaa(int on);
inline constexpr const char* kMantraSetFxaa = "mantra_set_fxaa";

// Widescreen (hud_layout.h): scale_x / scale_y = the picture's narrowing
// (16:9 / window aspect, or window aspect / 16:9 for taller windows; 1 = off).
MANTRA_EXPORT void mantra_set_widescreen(double scale_x, double scale_y);
inline constexpr const char* kMantraSetWidescreen = "mantra_set_widescreen";

// Widescreen: what fills the window around a movie's 16:9 frame
// (hud_layout.h): 0 black (the whole frame), 1 the frame enlarged to fill
// (cropped), 2 stretched, 3 the frame blurred.
MANTRA_EXPORT void mantra_set_movie_sides(int sides);
inline constexpr const char* kMantraSetMovieSides = "mantra_set_movie_sides";

// A Scaleform movie with a picture across its stage (an eyecatch, the
// results, "to be continued") is on screen: called each frame it is drawn;
// bars: the black bars baked in the picture, top and bottom, as a fraction
// of its height; -1: none, and what the movie draws beyond its picture is
// cut off (the sides stay blurred); -2: a menu's backdrop over the paused
// game (pause, GAME OVER): blurred sides, or with sides not blurred, the
// backdrop spread over the whole window. Its picture's draw then gets
// blurred sides, as a movie's (hud_layout.h).
MANTRA_EXPORT void mantra_show_framed(double bars);
inline constexpr const char* kMantraShowFramed = "mantra_show_framed";

// The movie playing, called for each frame decoded: its size and the black
// bars encoded in it, top and bottom, as a fraction of its height
// (movie_frame.h).
MANTRA_EXPORT void mantra_set_movie(int width, int height, double bars);
inline constexpr const char* kMantraSetMovie = "mantra_set_movie";

// How the window shows the 16:9 frame (movie_frame.h): aspect 0 fit, 1 fill,
// 2 stretch, 3 widescreen; movie_zoom: movies' own black bars removed (with
// the cutscene bars); window_aspect: its width / height.
MANTRA_EXPORT void mantra_set_presentation(int aspect, int movie_zoom, double window_aspect);
inline constexpr const char* kMantraSetPresentation = "mantra_set_presentation";
