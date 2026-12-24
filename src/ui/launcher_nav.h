#pragma once
// How a controller moves through the launcher (LauncherDialog::FeedGamepadNav
// reads the controllers and handles what both share: Back, LB / RB tabs,
// LT / RT pages, the Test and Setup tabs taking the controller): a pointer,
// as a mouse (the left stick moves it, the D-pad nudges it, A clicks, the
// right stick scrolls). How it looks is a CursorLook:
//   RingCursor:  a ring with a dot (the launcher's first);
//   ArrowCursor: a mouse pointer's arrow (as Android's launcher had);
//   GameCursor:  the game's own menu cursor (Buttons_I4E in Startup.xxx,
//                extracted with the chapter art: ExtractChapterArt).
// Chosen in Controls > Controller (launcher.cfg pad_cursor=, pad_cursor_speed=).

#include <array>
#include <cfloat>
#include <cstdint>
#include <memory>
#include <string>

#include <imgui.h>

namespace asura::ui {

// One frame of the controllers, merged (SDL_GamepadButton bits).
struct NavInput {
  uint32_t buttons = 0;
  float lx = 0, ly = 0, rx = 0, ry = 0;  // -1..1
  bool Down(int button) const { return (buttons >> button) & 1; }
};

// How the pointer looks, drawn with its tip (or middle) at `at`; `size` is
// a ring's radius at this window size (the others match it).
class CursorLook {
 public:
  virtual ~CursorLook() = default;
  virtual void Draw(ImDrawList* list, ImVec2 at, float size, bool pressed) const = 0;
};

class RingCursor final : public CursorLook {
 public:
  void Draw(ImDrawList* list, ImVec2 at, float size, bool pressed) const override;
};

class ArrowCursor final : public CursorLook {
 public:
  void Draw(ImDrawList* list, ImVec2 at, float size, bool pressed) const override;
};

class GameCursor final : public CursorLook {
 public:
  // The texture (64 x 64, the tip at 32, 20), drawn tilted as a mouse pointer.
  explicit GameCursor(ImTextureID texture) : texture_(texture) {}
  void Draw(ImDrawList* list, ImVec2 at, float size, bool pressed) const override;

 private:
  ImTextureID texture_;
};

// The looks Controls > Controller lists, as launcher.cfg names them.
inline constexpr const char* kCursorLooks[] = {"game", "ring", "arrow"};
// One of them by name; the game's without its texture (a copy not yet read)
// is the ring.
std::unique_ptr<CursorLook> MakeCursorLook(const std::string& name, ImTextureID game_texture);

class ControllerNav {
 public:
  // Gives ImGui this frame's input. Returns whether the controller was used.
  bool Feed(ImGuiIO& io, const NavInput& in);
  // Drawn over everything (the cursor), once a frame.
  void Draw();
  // Its speed: 1 crosses the window in about a second at full tilt.
  void SetSpeed(float speed) { speed_ = speed; }
  // Its size: 1 as made (a ring 1/70 of the window's short side).
  void SetSize(float size) { size_ = size; }
  void SetLook(std::unique_ptr<CursorLook> look) { look_ = std::move(look); }

 private:
  std::unique_ptr<CursorLook> look_ = std::make_unique<RingCursor>();
  float speed_ = 0.5f;
  float size_ = 1.0f;
  ImVec2 pointer_{-FLT_MAX, -FLT_MAX};  // where the real mouse pointer was last
  bool shown_ = false;  // the controller was used last (not the mouse)
  ImVec2 at_{0, 0};
  // The positions last given to ImGui: it may apply one a frame late, which
  // isn't the mouse moving it.
  std::array<ImVec2, 4> fed_{};
  int fed_count_ = 0;
  bool click_ = false;  // A down as the left mouse button
};


}  // namespace asura::ui
