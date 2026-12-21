#include "launcher_nav.h"

#include <algorithm>
#include <cmath>

#include <SDL3/SDL_gamepad.h>
#include <imgui_internal.h>

namespace asura::ui {

std::unique_ptr<ControllerNav> MakeControllerNav(bool cursor) {
  if (cursor) return std::make_unique<CursorNav>();
  return std::make_unique<FocusNav>();
}

// --- Focus ---------------------------------------------------------------------

bool FocusNav::Feed(ImGuiIO& io, const NavInput& in) {
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
  io.ConfigInputTrickleEventQueue = true;  // as ImGui has it (the cursor turns it off)
  auto down = [&](SDL_GamepadButton b) { return in.Down(b); };
  io.AddKeyEvent(ImGuiKey_GamepadDpadUp, down(SDL_GAMEPAD_BUTTON_DPAD_UP));
  io.AddKeyEvent(ImGuiKey_GamepadDpadDown, down(SDL_GAMEPAD_BUTTON_DPAD_DOWN));
  io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, down(SDL_GAMEPAD_BUTTON_DPAD_LEFT));
  io.AddKeyEvent(ImGuiKey_GamepadDpadRight, down(SDL_GAMEPAD_BUTTON_DPAD_RIGHT));
  io.AddKeyEvent(ImGuiKey_GamepadFaceDown, down(SDL_GAMEPAD_BUTTON_SOUTH));
  io.AddKeyEvent(ImGuiKey_GamepadFaceRight, down(SDL_GAMEPAD_BUTTON_EAST));
  // X (Square) isn't given to ImGui: held, it opens ImGui's window switcher
  // (ImGuiKey_NavGamepadMenu), and the launcher has no use for its menu layer.
  io.AddKeyEvent(ImGuiKey_GamepadFaceLeft, false);
  ImGui::GetCurrentContext()->ConfigNavWindowingWithGamepad = false;
  io.AddKeyEvent(ImGuiKey_GamepadFaceUp, down(SDL_GAMEPAD_BUTTON_NORTH));
  constexpr float kDead = 0.35f;
  auto stick = [&](float v) { return v > kDead ? (v - kDead) / (1 - kDead) : 0.0f; };
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, in.lx < -kDead, stick(-in.lx));
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, in.lx > kDead, stick(in.lx));
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, in.ly < -kDead, stick(-in.ly));
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, in.ly > kDead, stick(in.ly));
  return in.buttons != 0;
}

// --- Cursor --------------------------------------------------------------------

namespace {

// A stick past its dead zone, slow near it (for aiming) and fast at the edge.
void Shape(float x, float y, float* ox, float* oy) {
  constexpr float kDead = 0.2f;
  const float len = std::sqrt(x * x + y * y);
  if (len <= kDead) {
    *ox = *oy = 0;
    return;
  }
  const float t = std::min(1.0f, (len - kDead) / (1 - kDead));
  *ox = x / len * t * t;
  *oy = y / len * t * t;
}

// ImGui floors the mouse position it is given, so a fed 100.7 reads back 100.
bool Near(const ImVec2& a, const ImVec2& b) {
  return std::abs(a.x - b.x) <= 2.0f && std::abs(a.y - b.y) <= 2.0f;
}

}  // namespace

bool CursorNav::Feed(ImGuiIO& io, const NavInput& in) {
  io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
  io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
  ImGui::GetCurrentContext()->ConfigNavWindowingWithGamepad = false;
  // B still reaches the dialogs that read it (Cancel), without navigation.
  io.AddKeyEvent(ImGuiKey_GamepadFaceRight, in.Down(SDL_GAMEPAD_BUTTON_EAST));
  float mx, my, sx, sy;
  Shape(in.lx, in.ly, &mx, &my);
  Shape(in.rx, in.ry, &sx, &sy);
  // The D-pad nudges it, at a steady slow speed.
  mx += 0.25f * (float(in.Down(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) -
                 float(in.Down(SDL_GAMEPAD_BUTTON_DPAD_LEFT)));
  my += 0.25f * (float(in.Down(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) -
                 float(in.Down(SDL_GAMEPAD_BUTTON_DPAD_UP)));
  const bool a_down = in.Down(SDL_GAMEPAD_BUTTON_SOUTH);
  const bool used = mx != 0 || my != 0 || sx != 0 || sy != 0 || a_down;
  // The mouse (or a touch) moved the pointer somewhere it wasn't put: the
  // cursor hides until the controller is used again. Idle, it stays.
  // A position that is neither ours nor where the real pointer already was
  // (a window may resend the pointer's place without it moving).
  if (shown_ && fed_count_ && ImGui::IsMousePosValid(&io.MousePos)) {
    bool ours = false;
    for (int i = 0; i < fed_count_; ++i) ours |= Near(io.MousePos, fed_[i]);
    if (!ours && !Near(io.MousePos, pointer_)) {
      shown_ = false;
      pointer_ = io.MousePos;
    }
  }
  if (!shown_ && ImGui::IsMousePosValid(&io.MousePos)) pointer_ = io.MousePos;
  if (used && !shown_) {
    shown_ = true;
    fed_count_ = 0;
    // From where the mouse was, else the middle of the window.
    at_ = ImGui::IsMousePosValid(&io.MousePos)
              ? io.MousePos
              : ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
  }
  // ImGui takes a move and a wheel event in separate frames ("trickling"):
  // both sticks at once (a move and a scroll every frame) would grow its
  // queue, the cursor lagging ever further behind (and, as that isn't where
  // it was put, hiding). All of a frame's events at once while it's ours; the
  // mouse keeps trickling (a quick click's press and release in one frame).
  io.ConfigInputTrickleEventQueue = !shown_;
  if (!shown_) {
    if (click_) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      click_ = false;
    }
    return false;
  }
  // Across the window in about a second at full tilt.
  const float speed = std::max(io.DisplaySize.x, io.DisplaySize.y) * 1.1f * speed_;
  at_.x = std::clamp(at_.x + mx * speed * io.DeltaTime, 0.0f, std::max(0.0f, io.DisplaySize.x - 1));
  at_.y = std::clamp(at_.y + my * speed * io.DeltaTime, 0.0f, std::max(0.0f, io.DisplaySize.y - 1));
  io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
  io.AddMousePosEvent(at_.x, at_.y);
  if (!fed_count_ || !Near(fed_[0], at_)) {
    std::rotate(fed_.rbegin(), fed_.rbegin() + 1, fed_.rend());
    fed_[0] = at_;
    fed_count_ = std::min<int>(fed_count_ + 1, int(fed_.size()));
  }
  if (a_down != click_) {
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, a_down);
    click_ = a_down;
  }
  // The right stick scrolls what is under the cursor (vertical; sideways too).
  if (sx != 0 || sy != 0) io.AddMouseWheelEvent(-sx * 12.0f * io.DeltaTime, -sy * 12.0f * io.DeltaTime);
  return used;
}

// A ring with a dot, over everything (popups too).
void CursorNav::Draw() {
  if (!shown_) return;
  const ImGuiIO& io = ImGui::GetIO();
  const float r = std::max(9.0f, std::min(io.DisplaySize.x, io.DisplaySize.y) / 70.0f);
  ImDrawList* fg = ImGui::GetForegroundDrawList();
  fg->AddCircleFilled(at_, r, IM_COL32(20, 16, 14, click_ ? 170 : 110), 32);
  fg->AddCircle(at_, r, IM_COL32(250, 246, 238, 235), 32, std::max(2.0f, r / 5));
  fg->AddCircleFilled(at_, std::max(2.0f, r / 4), IM_COL32(204, 84, 46, 255), 16);
  ImGui::SetMouseCursor(ImGuiMouseCursor_None);  // the system's arrow would sit on it
}

}  // namespace asura::ui
