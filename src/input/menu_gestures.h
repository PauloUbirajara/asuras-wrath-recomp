#pragma once
// Touch gestures on the game's menus (menu_gestures.cpp): while one is up
// (game/scaleform_pointer.h MenuOnScreen), a finger drives it as a pad:
//   - swipe up / down / left / right: the d-pad, once per step of the drag
//     (a long drag scrolls on);
//   - tap: A (OK);
//   - long press (0.5 s, without moving): B (Back).
// Android's touches come as the mouse; on the desktop only with
// ASURA_MENU_GESTURES=1 (input/pad_remap.h TouchPadWanted).

namespace asura::input {

enum class GestureAction { kDown, kMove, kUp };

// A pointer event at (x, y) in a window of `width` x `height` (pixels).
// Called on the UI thread.
void MenuGesture(GestureAction action, float x, float y, int width, int height);

}  // namespace asura::input
