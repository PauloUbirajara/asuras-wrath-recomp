// Native Bink video decoding (FFmpeg's decoder in place of the game's
// recompiled one). See bink_native.cpp.
#pragma once

namespace asura::game {

// On by default; the launcher's Settings › Display › Native video decoding.
void SetNativeBink(bool on);

}  // namespace asura::game
