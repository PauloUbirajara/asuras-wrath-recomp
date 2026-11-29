#pragma once
// The game's frame rate: guest swaps counted by mantra (mantra_guest_swap_count),
// shown by the SDK's F3 overlay (ReXApp::SetGuestFrameStats) and, when
// Graphics > "Show the frame rate" is on, in a corner of the screen.

#include <imgui.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/overlay/debug_overlay.h>

namespace asura::ui {

// Frames per second over the last half second; zero with another GPU plugin.
rex::ui::FrameStats GuestFrameStats();

// Where the counter is drawn: 0 top left, 1 top right, 2 bottom left, 3 bottom right.
void SetFpsCorner(int corner);

class FpsCounterDialog : public rex::ui::ImGuiDialog {
 public:
  FpsCounterDialog(rex::ui::ImGuiDrawer* drawer, ImFont* font);

  // Redrawn with each game frame (which repaints anyway), not continuously:
  // on phones a continuous UI repaint competes with the game for the CPU and
  // GPU and delays the UI thread's events (Back).
  bool WantsContinuousPaint() const override { return false; }

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  ImFont* font_;
};

}  // namespace asura::ui
