#pragma once
// Touch and mouse on the game's menus (scaleform_pointer.cpp).
//
// The game's Scaleform (GFx 3.x) still has its mouse support: its menus are
// built from CLIK components, which take presses and releases. Taps and
// clicks on the window are handed to every movie as Scaleform mouse events,
// on the game thread, right before the movie advances.

namespace asura::game {

enum class PointerAction { kMove, kDown, kUp };

// A pointer event at (x, y) in the window, in physical pixels, for a window
// of `width` x `height`. Thread-safe.
void PostMenuPointer(PointerAction action, int x, int y, int width, int height);
// The same at (x, y) in the game's picture (0..1 each way).
void PostPicturePointer(PointerAction action, double x, double y);

// A tap at (x, y) in the window (physical pixels, `width` x `height`) on a
// menu: picks the row under it. The game's menus move their own cursor on the
// pad's Up/Down only (not the mouse), so a tap on a row of a menu's list
// presses Up/Down until its cursor is on that row, then A; elsewhere, A.
// Thread-safe; acted on by the game thread.
void PostMenuTap(int x, int y, int width, int height);
// The same for a pointer resting over a menu (desktop mouse hover): moves the
// cursor to the row under it, without A; elsewhere nothing.
void PostMenuHover(int x, int y, int width, int height);

// Back pressed on a menu (desktop right click; the pad's B goes too): in a
// Yes/No dialog with no cancel of its own ("Start episode?"), picks No.
// Thread-safe.
void PostMenuBack();
// The mouse wheel on a menu: `steps` rows down (up if negative), as the
// pad's Down / Up. Thread-safe.
void PostMenuWheel(int steps);

// A menu movie (pause, options, title, episode select, ...) was drawn in the
// last half second: taps belong to it, not to the touch controls.
bool MenuOnScreen();
// The controls' page (the pause menu's controls, the options' control
// type) was drawn in the last quarter second: it lists the play's keys with
// the help bar's glyphs. Thread-safe.
bool ControlsPageShown();

}  // namespace asura::game
