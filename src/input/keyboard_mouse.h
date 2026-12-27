#pragma once
// Keyboard and mouse as a controller (keyboard_mouse.cpp): the SDK's driver
// (rex/input/mnk) wrapped. The SDK keeps the window focus, the mouse capture
// and the keystrokes; the pad state is made here from the same keybind_*
// flags, with other rules for modifier keys:
//   - a bind of a modifier alone ("Shift", "Control", "Alt") is a button;
//   - a plain key works whatever modifiers are held (hold Shift and walk),
//     unless a bind of that key with those modifiers ("Shift+Up") is held:
//     that one wins.
// The SDK's rule (exact modifiers) made a lone Shift never fire and held
// Shift stop every other key.
//
// Modes: keyboard only, or keyboard and mouse (mnk_mouse): the mouse turns
// the camera (as the right stick; mnk_sensitivity, mnk_mouse_smoothing
// smooths it, off by default). The mouse moves at the desktop's speed.
// With a menu on screen (keyboard and mouse) the mouse is a pointer: hover
// picks a row, left click takes it, right click is B (game/scaleform_pointer.h).
// Keyboard only: WASD the left stick, IJKL the right; while a QTE prompt is
// on screen, the right stick's keys press the face buttons too (I Y, J X,
// K A, L B).
// Which binds play, and where the mouse's movement goes, is the control
// scheme's (control_scheme.h): the console's (keybind_*), or the pc one's
// (keyboard and mouse: its own keys for fights, rail shooters and QTEs).
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace rex::input {
class InputDriver;
}

namespace asura::input {

std::unique_ptr<rex::input::InputDriver> CreateKeyboardMouseDriver();

// The launcher's key (bind_launcher, Esc) pressed in game, from its bind
// (also on key repeats). While the keyboard plays and a game bind has the
// same key (Esc is Start, the pause menu, by default), a tap is that bind and
// a hold of 2 s opens the launcher; another key opens it at once. The press
// that opened or closed the launcher is taken until let go (no toggling while
// held). True when taken here; false: the caller toggles the launcher.
bool TakeLauncherKey(bool launcher_open);
// The launcher is open over the game: with keyboard and mouse the mouse
// leaves the camera and its cursor shows, as over the game's own menus.
void SetLauncherOverGame(bool open);
// What a 2 s hold does (called on the input polling thread or the UI thread).
void SetLauncherOpener(std::function<void()> open);

// Testing (ASURA_INPUT_SCRIPT KEY<keys>): presses or releases keys ("Shift+W")
// as if typed in the game's window.
void DebugKeys(const std::string& keys, bool down);
// Testing: the pad this driver made last (buttons as X_INPUT_GAMEPAD_*).
struct DebugPadState {
  uint16_t buttons = 0;
  int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};
DebugPadState DebugPad();

// The default keys for a keybind_* flag in either mode; nullptr: the
// SDK's default.
const char* DefaultKeys(const char* flag, bool mouse);

}  // namespace asura::input
