#pragma once
// How a controller moves through the launcher (LauncherDialog::FeedGamepadNav
// reads the controllers and handles what both share: Back, LB / RB tabs,
// LT / RT pages, the Test and Setup tabs taking the controller).
//   FocusNav: ImGui's own navigation, item to item (the D-pad and left stick
//             move the focus, A presses).
//   CursorNav: a pointer, as a mouse (the left stick moves it, the D-pad
//             nudges it, A clicks, the right stick scrolls).
// Chosen in Controls > Controller (launcher.cfg pad_nav=, pad_cursor_speed=).

#include <array>
#include <cfloat>
#include <cstdint>
#include <memory>

#include <imgui.h>

namespace asura::ui {

// One frame of the controllers, merged (SDL_GamepadButton bits).
struct NavInput {
  uint32_t buttons = 0;
  float lx = 0, ly = 0, rx = 0, ry = 0;  // -1..1
  bool Down(int button) const { return (buttons >> button) & 1; }
};

class ControllerNav {
 public:
  virtual ~ControllerNav() = default;
  // Gives ImGui this frame's input. Returns whether the controller was used.
  virtual bool Feed(ImGuiIO& io, const NavInput& in) = 0;
  // Drawn over everything (the cursor), once a frame.
  virtual void Draw() {}
  // A new tab or page puts the focus on its first item (FocusNav only).
  virtual bool MovesFocus() const = 0;
  // The cursor's speed (Controls > Controller); FocusNav has none.
  virtual void SetSpeed(float) {}
};

class FocusNav final : public ControllerNav {
 public:
  bool Feed(ImGuiIO& io, const NavInput& in) override;
  bool MovesFocus() const override { return true; }
};

class CursorNav final : public ControllerNav {
 public:
  bool Feed(ImGuiIO& io, const NavInput& in) override;
  void Draw() override;
  bool MovesFocus() const override { return false; }
  // Its speed: 1 crosses the window in about a second at full tilt.
  void SetSpeed(float speed) override { speed_ = speed; }

 private:
  float speed_ = 0.5f;
  ImVec2 pointer_{-FLT_MAX, -FLT_MAX};  // where the real mouse pointer was last
  bool shown_ = false;  // the controller was used last (not the mouse)
  ImVec2 at_{0, 0};
  // The positions last given to ImGui: it may apply one a frame late, which
  // isn't the mouse moving it.
  std::array<ImVec2, 4> fed_{};
  int fed_count_ = 0;
  bool click_ = false;  // A down as the left mouse button
};

std::unique_ptr<ControllerNav> MakeControllerNav(bool cursor);

}  // namespace asura::ui
