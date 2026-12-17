// Smooth cutscene camera above 30 fps (Settings > Enhancements > Cutscenes).
//
// The cutscenes' Matinee move tracks are baked with a key every 1/30 s and
// zero tangents, so above 30 fps the camera eases to a stop at every key
// (30 Hz judder). With smoothing on, each such track gets clamped Catmull-Rom
// tangents the first time it is evaluated, and shot cuts snap at their key
// (matinee_curves.cpp).
#pragma once

namespace asura::game {

// launcher.cfg smooth_cutscenes; at start (tracks already smoothed stay so).
// ASURA_SMOOTH_MATINEE=0/1 in the environment wins.
void SetMatineeSmoothing(bool on);

}  // namespace asura::game
