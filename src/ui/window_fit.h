#pragma once
// Keeps a window inside its display's work area (window_fit.cpp).
//
// The SDK opens the window at the configured logical size times the display
// scale: 1280x720 at Windows' 150% is 1920x1080, taller than a 1080-line
// screen once the taskbar and title bar are counted, so the title bar (with
// minimize) and the launcher's Play button ended up off screen.

namespace asura::ui {

// Shrinks each open, windowed SDL window that doesn't fit its display's
// usable area (keeping its shape) and moves it fully onto that area. Windows
// that fit are left where they are. No-op on Android and for fullscreen,
// maximized or minimized windows. Call on the UI thread.
void FitWindowsOnScreen();

}  // namespace asura::ui
