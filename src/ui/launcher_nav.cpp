#include "launcher_nav.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include <SDL3/SDL_gamepad.h>
#include <imgui_internal.h>

namespace asura::ui {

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

bool ControllerNav::Feed(ImGuiIO& io, const NavInput& in) {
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

void ControllerNav::Draw() {
  if (!shown_) return;
  const ImGuiIO& io = ImGui::GetIO();
  const float r = std::max(9.0f, std::min(io.DisplaySize.x, io.DisplaySize.y) / 70.0f) * size_;
  // Over everything (popups too).
  look_->Draw(ImGui::GetForegroundDrawList(), at_, r, click_);
  ImGui::SetMouseCursor(ImGuiMouseCursor_None);  // the system's arrow would sit on it
}

// --- Looks ---------------------------------------------------------------------

std::unique_ptr<CursorLook> MakeCursorLook(const std::string& name, ImTextureID game_texture) {
  if (name == "arrow") return std::make_unique<ArrowCursor>();
  if (name == "game" && game_texture) return std::make_unique<GameCursor>(game_texture);
  return std::make_unique<RingCursor>();
}

void RingCursor::Draw(ImDrawList* fg, ImVec2 at, float r, bool pressed) const {
  fg->AddCircleFilled(at, r, IM_COL32(20, 16, 14, pressed ? 170 : 110), 32);
  fg->AddCircle(at, r, IM_COL32(250, 246, 238, 235), 32, std::max(2.0f, r / 5));
  fg->AddCircleFilled(at, std::max(2.0f, r / 4), IM_COL32(204, 84, 46, 255), 16);
}

void ArrowCursor::Draw(ImDrawList* fg, ImVec2 at, float r, bool pressed) const {
  // A mouse pointer's arrow, its tip at `at` (Android's ArrowCursor shape),
  // clockwise as ImGui's anti-aliased fill wants. Its dark edge is the arrow
  // stamped around it in 8 directions under the light one: a thick outline
  // (AddPolyline) mitred into spikes at the arrow's sharp corners.
  static constexpr ImVec2 kArrow[] = {{0, 0},  {16.5f, 15}, {9.5f, 15}, {13.5f, 23.5f},
                                      {10, 25}, {6, 16.5f},  {0, 22}};
  constexpr int n = int(std::size(kArrow));
  const float k = r / 10.0f;
  const float edge = std::max(1.2f, 1.3f * k);
  ImVec2 points[n];
  auto place = [&](float dx, float dy) {
    for (int i = 0; i < n; ++i) points[i] = ImVec2(at.x + kArrow[i].x * k + dx, at.y + kArrow[i].y * k + dy);
  };
  for (int i = 0; i < 8; ++i) {
    const float angle = float(i) * 0.7853982f;
    place(std::cos(angle) * edge, std::sin(angle) * edge);
    fg->AddConcavePolyFilled(points, n, IM_COL32(26, 21, 18, 255));
  }
  place(0, 0);
  fg->AddConcavePolyFilled(points, n, pressed ? IM_COL32(214, 206, 192, 255) : IM_COL32(245, 242, 235, 255));
}

void GameCursor::Draw(ImDrawList* fg, ImVec2 at, float r, bool pressed) const {
  // The diamond is 44 of the texture's 64 high, its tip at (32, 20); tilted
  // as a mouse pointer (its tip up and left), turned 30 degrees about the tip.
  const float k = 3.4f * r / 44.0f;
  const float c = std::cos(-0.5236f), s = std::sin(-0.5236f);
  auto corner = [&](float x, float y) {
    x = (x - 32) * k, y = (y - 20) * k;
    return ImVec2(at.x + x * c - y * s, at.y + x * s + y * c);
  };
  fg->AddImageQuad(texture_, corner(0, 0), corner(64, 0), corner(64, 64), corner(0, 64), ImVec2(0, 0),
                   ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1),
                   pressed ? IM_COL32(200, 190, 180, 255) : IM_COL32_WHITE);
}

}  // namespace asura::ui
