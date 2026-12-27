// The fights' over-the-shoulder aim (aim_shot.cpp): holding the shot (X)
// charges, then the camera goes over the shoulder and the left stick moves
// the sight (BCPlayerController.AimShotAimingCtrl reads RawJoyUp/Right; the
// camera's stick is ignored); letting go fires.
#pragma once

namespace rex {
class Runtime;
}

namespace asura::game {

#ifdef __ANDROID__
// The keyboard and mouse's: not on Android.
inline void StartAimShotWatch(rex::Runtime*) {}
inline bool AimShotActive() { return false; }
inline void AimShotMouse() {}
#else
// Watches the aim's script (with the frame scaling's natives; once).
void StartAimShotWatch(rex::Runtime* runtime);
// The aim is on now (any thread).
bool AimShotActive();
// The mouse moves the sight (input thread, each poll): the game's sight is
// kAimShotMouseSpeed times as fast, so the mouse's pushes (each poll's
// movement, a quarter of the stick's for as much) move it as the mouse
// does, past what a full push would.
void AimShotMouse();
#endif
constexpr float kAimShotMouseSpeed = 4.0f;

}  // namespace asura::game
