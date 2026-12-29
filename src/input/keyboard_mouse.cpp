// Keyboard and mouse as a controller (keyboard_mouse.h).
#include "keyboard_mouse.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_keyboard.h>
#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/input/input_driver.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

#include "active_device.h"
#include "control_scheme.h"
#include "../game/qte_prompt_style.h"
#include "../game/button_prompts.h"
#include "../game/aim_shot.h"
#include "../game/game_state.h"
#include "../game/scaleform_pointer.h"
#include "pad_remap.h"

REXCVAR_DEFINE_BOOL(mnk_mouse_smoothing, false, "Input",
                    "Smooth the mouse's camera turns over ~40 ms (keyboard and mouse)");
REXCVAR_DEFINE_STRING(mnk_qte_mash, "wasd", "Input",
                      "PC controls, QTEs: mash prompts mashed with wasd (each press of W, A, S "
                      "or D) or button (the prompt's own key)");
REXCVAR_DEFINE_STRING(mnk_qte_rotate, "wasd", "Input",
                      "PC controls, QTEs: stick rotations turned with wasd (the stick's keys) "
                      "or mouse (circles)");

namespace asura::input {
namespace {

using namespace rex::input;
using rex::X_RESULT;
using rex::X_STATUS;
using rex::ui::VirtualKey;

std::mutex g_open_mutex;
std::function<void()> g_open_launcher;  // SetLauncherOpener
std::atomic<bool> g_launcher_over_game{false};  // SetLauncherOverGame

constexpr uint8_t kModShift = 1, kModCtrl = 2, kModAlt = 4;

uint8_t ModifierBit(VirtualKey vk) {
  switch (vk) {
    case VirtualKey::kShift: return kModShift;
    case VirtualKey::kControl: return kModCtrl;
    case VirtualKey::kMenu: return kModAlt;
    default: return 0;
  }
}

// One alternative of a bind: a key and the modifiers it needs.
struct Token {
  uint8_t mods = 0;
  uint8_t key = 0;
};

std::vector<Token> ParseBind(std::string_view text) {
  std::vector<Token> out;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    std::string_view token = text.substr(0, comma);
    text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    while (!token.empty() && token.front() == ' ') token.remove_prefix(1);
    while (!token.empty() && token.back() == ' ') token.remove_suffix(1);
    Token t;
    for (;;) {
      const size_t plus = token.find('+');
      if (plus == std::string_view::npos || plus == 0) break;
      const std::string_view head = token.substr(0, plus);
      const uint8_t bit = head == "Shift"                       ? kModShift
                          : head == "Ctrl" || head == "Control" ? kModCtrl
                          : head == "Alt"                       ? kModAlt
                                                                : 0;
      if (!bit) break;
      t.mods |= bit;
      token.remove_prefix(plus + 1);
    }
    const VirtualKey vk = rex::ui::ParseVirtualKey(token);
    if (vk == VirtualKey::kNone || uint32_t(vk) > 255) continue;
    t.key = uint8_t(vk);
    out.push_back(t);
  }
  return out;
}

// The pad state's button bits, by Target (control_scheme.h; the triggers
// and the sticks are axes).
constexpr uint16_t kButtonBits[] = {
    X_INPUT_GAMEPAD_A,          X_INPUT_GAMEPAD_B,          X_INPUT_GAMEPAD_X,
    X_INPUT_GAMEPAD_Y,          X_INPUT_GAMEPAD_LEFT_SHOULDER, X_INPUT_GAMEPAD_RIGHT_SHOULDER,
    0,                          0,                          X_INPUT_GAMEPAD_LEFT_THUMB,
    X_INPUT_GAMEPAD_RIGHT_THUMB, X_INPUT_GAMEPAD_BACK,      X_INPUT_GAMEPAD_START,
    X_INPUT_GAMEPAD_GUIDE,      X_INPUT_GAMEPAD_DPAD_UP,    X_INPUT_GAMEPAD_DPAD_DOWN,
    X_INPUT_GAMEPAD_DPAD_LEFT,  X_INPUT_GAMEPAD_DPAD_RIGHT,
};

class KeyboardMouseDriver final : public InputDriver,
                                  public rex::ui::WindowInputListener,
                                  public rex::ui::WindowListener {
 public:
  KeyboardMouseDriver()
      : InputDriver(nullptr, 0), inner_(std::make_unique<mnk::MnkInputDriver>(nullptr, 0)) {
    inner_->set_is_active_callback([this] { return is_active(); });
    instance = this;
    // The mouse at the desktop's speed (its pointer speed setting), where
    // the system has one, before the sensitivity.
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");
  }
  ~KeyboardMouseDriver() override {
    if (instance == this) instance = nullptr;
    Detach();
  }

  X_STATUS Setup() override { return inner_->Setup(); }
  void EnumerateDevices(std::vector<DeviceInfo>& out) override { inner_->EnumerateDevices(out); }
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags, X_INPUT_CAPABILITIES* out) override {
    return inner_->GetDeviceCapabilities(id, flags, out);
  }
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override {
    return inner_->SetDeviceVibration(id, vibration);
  }
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags, X_INPUT_KEYSTROKE* out) override {
    return inner_->GetDeviceKeystroke(id, flags, out);
  }

  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out) override {
    // The SDK's own state: the device's presence, focus and mouse capture.
    X_INPUT_STATE theirs{};
    const X_RESULT result = inner_->GetDeviceState(id, &theirs);
    if (result != X_ERROR_SUCCESS || !out) return result;
    if (rex::cvar::GetFlagByName("mnk_passthrough") == "true") return result;
    std::lock_guard lock(mutex_);
    std::memset(out, 0, sizeof(*out));
    out->packet_number = ++packet_;
    PollLauncherKeyLocked();  // also while the launcher is open or unfocused
    // Scripted keys (testing) play without the window's focus.
    if ((!is_active() || !focus_) && !scripted_) {
      mouse_dx_ = mouse_dy_ = 0;
      look_x_ = look_y_ = 0;
      return result;
    }
    Refresh();
    MenuMouse();
    bool down[256];
    {
      // The launcher's key: not a game key while its hold goes on (or the
      // press that opened the launcher is held); a tap presses it briefly.
      const uint32_t launcher = LauncherVk();
      std::memcpy(down, down_, sizeof(down));
      if (launcher && (holding_ || latched_)) down[launcher] = false;
      if (pulse_vk_ && std::chrono::steady_clock::now() < pulse_until_) down[pulse_vk_] = true;
    }
    // The binds of the section on screen (the pc scheme's: one set each).
    const Section section = CurrentSection();
    const int set = scheme_->SetOf(section);
    game::KeyboardPromptsOnRail(section == Section::kRail);
    if (set != set_) {
      // Keys held from the last set's play press no button of this one
      // until let go (W walking when a QTE's prompt shows is not its Y);
      // the sticks follow them at once.
      if (set_ >= 0) {
        REXLOG_DEBUG("Keyboard: {} controls, {}", scheme_->Name(), SectionName(section));
      }
      set_ = set;
      std::memcpy(stale_, down, sizeof(stale_));
    }
    for (int vk = 0; vk < 256; ++vk) stale_[vk] = stale_[vk] && down[vk];
    bool held[kTargetCount] = {};
    Evaluate(held, down, set);
    std::memcpy(held_last_, held, sizeof(held_last_));
    if (menu_back_) held[kB] = true;
    // During a QTE the right stick's keys (IJKL) are the face buttons too,
    // by place: up Y, left X, down A, right B. A key already held (turning
    // the camera) when the prompt shows presses nothing until let go.
    {
      constexpr Target kStick[4] = {kRUp, kRLeft, kRDown, kRRight};
      constexpr Target kFace[4] = {kY, kX, kA, kB};
      const bool qte = scheme_->QteStickFaces() && game::QtePromptShown();
      for (int i = 0; i < 4; ++i) {
        if (qte && !qte_) qte_blocked_[i] = held[kStick[i]];
        if (!held[kStick[i]]) qte_blocked_[i] = false;
        if (qte && !qte_blocked_[i]) held[kFace[i]] |= held[kStick[i]];
      }
      qte_ = qte;
    }
    // The pc scheme's QTEs: a mash prompt is mashed with WASD (each press
    // of one, the asked button's press), not the stick (mnk_qte_mash).
    const bool pc_qte = section == Section::kQte && scheme_ == &PcScheme();
    const bool mash_wasd = pc_qte && rex::cvar::GetFlagByName("mnk_qte_mash") != "button";
    Mash(held, mash_wasd ? game::MashPromptButton() : -1);
    X_INPUT_GAMEPAD& pad = out->gamepad;
    uint16_t buttons = 0;
    for (int t = 0; t < int(std::size(kButtonBits)); ++t) {
      if (held[t]) buttons |= kButtonBits[t];
    }
    pad.buttons = buttons;
    pad.left_trigger = held[kLT] ? 255 : 0;
    pad.right_trigger = held[kRT] ? 255 : 0;
    if (!TouchPadWanted()) {
      // The menu's own presses (the mouse's hover and clicks: Up/Down to a
      // row, then A), which the touch pad plays where it is.
      uint8_t lt = 0, rt = 0;
      pad.buttons = uint16_t(pad.buttons | TouchPulseButtons(&lt, &rt));
      pad.left_trigger = std::max(pad.left_trigger, lt);
      pad.right_trigger = std::max(pad.right_trigger, rt);
    }
    auto axis = [&](Target neg, Target pos) { return float(held[pos]) - float(held[neg]); };
    float lx = axis(kLLeft, kLRight), ly = axis(kLDown, kLUp);
    float rx = axis(kRLeft, kRRight), ry = axis(kRDown, kRUp);
    // Diagonals at full length (keys give a square).
    if (lx && ly) lx *= 0.7071f, ly *= 0.7071f;
    if (rx && ry) rx *= 0.7071f, ry *= 0.7071f;
    float mx = 0, my = 0;
    MouseLook(&mx, &my);
    // A QTE's stick rotation (mnk_qte_rotate mouse): the mouse's circles
    // turn the sticks (where it goes, full push).
    if (pc_qte && game::RotatePromptShown() && rex::cvar::GetFlagByName("mnk_mouse") == "true" &&
        rex::cvar::GetFlagByName("mnk_qte_rotate") == "mouse") {
      constexpr float kKeep = 0.6f, kMoving = 0.05f;
      spin_x_ = spin_x_ * kKeep + mx * (1.0f - kKeep);
      spin_y_ = spin_y_ * kKeep + my * (1.0f - kKeep);
      if (const float push = std::hypot(spin_x_, spin_y_); push > kMoving) {
        lx = rx = spin_x_ / push;
        ly = ry = -spin_y_ / push;
      }
      mx = my = 0;
    } else {
      spin_x_ = spin_y_ = 0;
    }
    // The fights' over-the-shoulder aim and the rail shooters: the left stick
    // moves their sight (one game function: AimShotAimingCtrl), the camera's
    // is ignored.
    const bool aim = (section == Section::kFight && game::AimShotActive()) || section == Section::kRail;
    if (aim && rex::cvar::GetFlagByName("mnk_mouse") == "true") {
      // As the mouse moves: each poll's movement, no lift, the game's sight
      // made faster for it (game/aim_shot.h), so it follows the mouse.
      constexpr float kAimGain = 1.6f;
      game::AimShotMouse();
      lx = std::clamp(lx + mx * kAimGain / game::kAimShotMouseSpeed, -1.0f, 1.0f);
      ly = std::clamp(ly - my * kAimGain / game::kAimShotMouseSpeed, -1.0f, 1.0f);
      mx = my = 0;
    }
    switch (aim ? MouseStick::kNone : scheme_->Mouse(set)) {
      case MouseStick::kLeft: {
        // The rail shooters' sight: faster than the camera, and lifted past
        // the stick's dead zone so small moves move it.
        constexpr float kRailGain = 1.6f, kRailLift = 0.2f;
        mx *= kRailGain;
        my *= kRailGain;
        if (const float push = std::hypot(mx, my); push > 0.002f) {
          const float lifted = std::min(1.0f, kRailLift + (1.0f - kRailLift) * push);
          mx *= lifted / push;
          my *= lifted / push;
        }
        lx = std::clamp(lx + mx, -1.0f, 1.0f);
        ly = std::clamp(ly - my, -1.0f, 1.0f);
        break;
      }
      case MouseStick::kRight:
        rx = std::clamp(rx + mx, -1.0f, 1.0f);
        ry = std::clamp(ry - my, -1.0f, 1.0f);
        break;
      case MouseStick::kNone:
        break;
    }
    auto s16 = [](float v) { return int16_t(std::clamp(v, -1.0f, 1.0f) * 32767.0f); };
    pad.thumb_lx = s16(lx);
    pad.thumb_ly = s16(ly);
    pad.thumb_rx = s16(rx);
    pad.thumb_ry = s16(ry);
    {
      std::lock_guard lock(last_mutex_);
      last_ = pad;  // DebugPad
    }
    return result;
  }

  void OnWindowAvailable(rex::ui::Window* window) override {
    inner_->OnWindowAvailable(window);
    if (!window) return;
    window_ = window;
    window->AddInputListener(this, window_z_order());
    window->AddListener(this);
  }

  // Window input (UI thread). Nothing is marked handled: the SDK's driver
  // and the menus see the same events.
  void OnKeyDown(rex::ui::KeyEvent& e) override { Key(uint32_t(e.virtual_key()), true); }
  void OnKeyUp(rex::ui::KeyEvent& e) override { Key(uint32_t(e.virtual_key()), false); }
  // On a menu (keyboard and mouse) the mouse is a pointer: hovering a row
  // picks it, the left button takes it (a row: there, then A; a help-bar
  // prompt: its button; elsewhere A), the right is B. (Android's touches do
  // the same through the menu gestures; the app's MenuPointer also hands
  // the click to the movie.)
  void OnMouseDown(rex::ui::MouseEvent& e) override {
    // The launcher over the game has the mouse (its own window's events):
    // its clicks are not the game's.
    if (LauncherOver()) return;
    if (menu_mouse_ && window_) {
      NoteKeyboard();
      if (e.button() == rex::ui::MouseEvent::Button::kLeft) {
        menu_click_ = !TouchPadWanted();  // (the gestures have it there)
        return;  // not B too
      }
      if (e.button() == rex::ui::MouseEvent::Button::kRight) {
        menu_back_ = true;
        game::PostMenuBack();
        return;
      }
    }
    Key(MouseKey(e), true);
  }
  void OnMouseUp(rex::ui::MouseEvent& e) override {
    if (e.button() == rex::ui::MouseEvent::Button::kRight) menu_back_ = false;
    if (LauncherOver()) {
      // (A click begun before the launcher opened: let go, no tap.)
      menu_click_ = false;
      Key(MouseKey(e), false);
      return;
    }
    if (e.button() == rex::ui::MouseEvent::Button::kLeft && menu_click_.exchange(false)) {
      if (menu_mouse_ && window_) {
        game::PostMenuTap(e.x(), e.y(), int(window_->GetActualPhysicalWidth()),
                          int(window_->GetActualPhysicalHeight()));
      }
      return;
    }
    Key(MouseKey(e), false);
  }
  // On a menu the wheel moves its cursor a row a notch (the pad's Up / Down).
  void OnMouseWheel(rex::ui::MouseEvent& e) override {
    if (LauncherOver() || !menu_mouse_ || !window_) return;
    wheel_ += e.scroll_y();
    const int steps = wheel_ / int(rex::ui::MouseEvent::kScrollPerDetent);
    if (steps == 0) return;
    wheel_ -= steps * int(rex::ui::MouseEvent::kScrollPerDetent);
    NoteKeyboard();
    game::PostMenuWheel(-steps);  // (up is +)
  }
  void OnMouseMove(rex::ui::MouseEvent& e) override {
    if (LauncherOver()) return;
    if (menu_mouse_ && window_) {
      if ((e.x() != hover_x_ || e.y() != hover_y_) && HoverArmed(e.x(), e.y())) {
        game::PostMenuHover(e.x(), e.y(), int(window_->GetActualPhysicalWidth()),
                            int(window_->GetActualPhysicalHeight()));
      }
      return;
    }
    std::lock_guard lock(mutex_);
    mouse_dx_ += e.dx();
    mouse_dy_ += e.dy();
  }
  // Hovering picks rows only while the mouse is what the player uses: once
  // it has moved a real distance (kHoverArm of the window's height) since
  // the controller or a key was last used. A mouse nudged, or resting while
  // the controller walks the menu, leaves the cursor where the pad put it.
  bool HoverArmed(int x, int y) {
    const uint32_t pads = ControllerUses();
    if (pads != hover_pads_ || keys_used_.exchange(false)) {
      hover_pads_ = pads;
      hover_armed_ = false;
      hover_travel_ = 0;
    }
    const bool first = hover_x_ < 0;
    const int dx = first ? 0 : x - hover_x_, dy = first ? 0 : y - hover_y_;
    hover_x_ = x;
    hover_y_ = y;
    if (hover_armed_) return true;
    hover_travel_ += std::abs(dx) + std::abs(dy);
    const int height = window_ ? int(window_->GetActualPhysicalHeight()) : 720;
    if (hover_travel_ < std::max(16, int(height * kHoverArm))) return false;
    hover_armed_ = true;
    NoteKeyboard();
    return true;
  }
  static constexpr float kHoverArm = 0.04f;

  void OnLostFocus(rex::ui::UISetupEvent&) override {
    std::lock_guard lock(mutex_);
    focus_ = false;
    holding_ = false;
    std::memset(down_, 0, sizeof(down_));
  }
  void OnGotFocus(rex::ui::UISetupEvent&) override {
    std::lock_guard lock(mutex_);
    focus_ = true;
  }
  void OnClosing(rex::ui::UIEvent&) override { Detach(); }

  static KeyboardMouseDriver* instance;
  DebugPadState LastPad() {
    std::lock_guard lock(last_mutex_);
    return {last_.buttons, last_.thumb_lx, last_.thumb_ly, last_.thumb_rx, last_.thumb_ry};
  }

  // The launcher's key (bind_launcher) went down, or repeated, in game.
  // When a game bind has the same key (Esc: Start, the pause menu) and the
  // keyboard plays, a tap is that bind and a hold of 2 s opens the launcher;
  // else it opens (or goes back in) the launcher at once. Either way the
  // press that opened or closed it does nothing more until let go (it
  // repeats). True when taken here; false: the caller toggles the launcher.
  bool TakeLauncherKey(bool launcher_open) {
    if (rex::cvar::GetFlagByName("mnk_mode") != "true") return false;
    std::lock_guard lock(mutex_);
    if (latched_) return true;
    const uint32_t vk = LauncherVk();
    if (launcher_open || !vk || !SharedWithGame(vk)) {
      latched_ = vk != 0;
      return false;
    }
    if (!holding_) {
      holding_ = true;
      hold_start_ = std::chrono::steady_clock::now();
    }
    return true;
  }
  void DebugKey(uint32_t vk, bool down) {
    scripted_ = true;
    Key(vk, down);
  }

 private:
  static uint32_t MouseKey(const rex::ui::MouseEvent& e) {
    switch (e.button()) {
      case rex::ui::MouseEvent::Button::kLeft: return uint32_t(VirtualKey::kLButton);
      case rex::ui::MouseEvent::Button::kRight: return uint32_t(VirtualKey::kRButton);
      case rex::ui::MouseEvent::Button::kMiddle: return uint32_t(VirtualKey::kMButton);
      default: return 0;
    }
  }


  void Key(uint32_t vk, bool down) {
    if (!vk || vk > 255) return;
    // Left/right modifier keys count as the plain one too.
    const VirtualKey key = VirtualKey(vk);
    if (key == VirtualKey::kLShift || key == VirtualKey::kRShift) vk = uint32_t(VirtualKey::kShift);
    if (key == VirtualKey::kLControl || key == VirtualKey::kRControl) {
      vk = uint32_t(VirtualKey::kControl);
    }
    if (key == VirtualKey::kLMenu || key == VirtualKey::kRMenu) vk = uint32_t(VirtualKey::kMenu);
    std::lock_guard lock(mutex_);
    // Only a key that plays (a bind's): Alt+Tab or a screenshot key leaves
    // the prompts alone.
    if (down && !down_[vk] && UsedByBind(vk)) {
      NoteKeyboard();
      // A key (not a mouse button): the menu's cursor is the keys' now.
      if (vk > uint32_t(VirtualKey::kXButton2)) keys_used_ = true;
    }
    down_[vk] = down;
  }
  static bool LauncherOver() { return g_launcher_over_game.load(std::memory_order_relaxed); }
  static void NoteKeyboard() {
    if (rex::cvar::GetFlagByName("mnk_mode") == "true") NoteInputDevice(InputDevice::kKeyboard);
  }
  // A game bind (or the launcher's) has the key, alone or as a modifier.
  bool UsedByBind(uint32_t vk) const {
    if (vk == LauncherVk()) return true;
    const uint8_t mod = ModifierBit(VirtualKey(vk));
    for (int set = 0; set < set_count_; ++set) {
      for (const auto& bind : binds_[set]) {
        for (const Token& t : bind) {
          if (t.key == vk || (mod && (t.mods & mod))) return true;
        }
      }
    }
    return false;
  }

  // The scheme in play (control_scheme.h), its binds re-read when a flag
  // changed.
  void Refresh() {
    const ControlScheme* scheme = &ActiveScheme();
    if (scheme != scheme_) {
      if (scheme_) REXLOG_DEBUG("Keyboard: {} controls", scheme->Name());
      scheme_ = scheme;
      set_ = -1;
      for (auto& set : bind_text_) set.fill({});
      for (auto& set : binds_) set.fill({});
    }
    set_count_ = std::min(scheme->SetCount(), kSectionCount);
    for (int set = 0; set < set_count_; ++set) {
      for (int t = 0; t < kTargetCount; ++t) {
        const std::string flag = scheme->Flag(set, Target(t));
        std::string text = flag.empty() ? std::string() : rex::cvar::GetFlagByName(flag);
        if (text == bind_text_[set][t]) continue;
        bind_text_[set][t] = std::move(text);
        binds_[set][t] = ParseBind(bind_text_[set][t]);
      }
    }
  }

  void Evaluate(bool (&held)[kTargetCount], const bool (&down)[256], int set) const {
    const auto& binds = binds_[set];
    uint8_t live = 0;
    if (down[uint32_t(VirtualKey::kShift)]) live |= kModShift;
    if (down[uint32_t(VirtualKey::kControl)]) live |= kModCtrl;
    if (down[uint32_t(VirtualKey::kMenu)]) live |= kModAlt;
    // Keys taken by a held combo ("Shift+Up"): their plain binds stay off.
    bool taken[256] = {};
    for (const auto& bind : binds) {
      for (const Token& t : bind) {
        if (t.mods && (live & t.mods) == t.mods && down[t.key]) taken[t.key] = true;
      }
    }
    for (int i = 0; i < kTargetCount; ++i) {
      for (const Token& t : binds[i]) {
        if (!down[t.key]) continue;
        // (A button already held goes on.)
        if (IsButton(i) && stale_[t.key] && !held_last_[i]) continue;
        if (t.mods ? (live & t.mods) == t.mods : !taken[t.key]) {
          held[i] = true;
          break;
        }
      }
    }
  }

  // bind_launcher's key, or 0.
  static uint32_t LauncherVk() {
    const uint32_t vk = uint32_t(rex::ui::ParseVirtualKey(rex::cvar::GetFlagByName("bind_launcher")));
    return vk < 256 ? vk : 0;
  }
  // A game bind uses the key alone.
  bool SharedWithGame(uint32_t vk) const {
    for (int set = 0; set < set_count_; ++set) {
      for (const auto& bind : binds_[set]) {
        for (const Token& t : bind) {
          if (t.key == vk && !t.mods) return true;
        }
      }
    }
    return false;
  }
  // The launcher's key physically held: SDL's keyboard state (the bind may
  // take its events, and the launcher its release); scripted keys: down_.
  bool LauncherKeyHeld(uint32_t vk) const {
    if (!scripted_) {
      const SDL_Scancode sc =
          SDL_GetScancodeFromName(rex::cvar::GetFlagByName("bind_launcher").c_str());
      int count = 0;
      const bool* state = SDL_GetKeyboardState(&count);
      if (sc != SDL_SCANCODE_UNKNOWN && state && int(sc) < count) return state[sc];
    }
    return down_[vk];
  }
  // The launcher's key held for kLauncherHold: the launcher opens (no game
  // bind); let go before: a tap. On the input polling thread.
  static constexpr auto kLauncherHold = std::chrono::milliseconds(2000);
  void PollLauncherKeyLocked() {
    const uint32_t vk = LauncherVk();
    const bool held = vk && LauncherKeyHeld(vk);
    if (latched_ && !held) {
      // The launcher over the game takes the window's key events: its
      // release may never come here, and the key, Start's too, would stay
      // down (a press of Start once the latch ends).
      latched_ = false;
      if (vk) down_[vk] = false;
    }
    if (!holding_) return;
    const auto now = std::chrono::steady_clock::now();
    if (!held) {
      holding_ = false;
      pulse_vk_ = vk;
      pulse_until_ = now + std::chrono::milliseconds(150);
      return;
    }
    if (now - hold_start_ < kLauncherHold) return;
    holding_ = false;
    latched_ = true;
    REXLOG_DEBUG("Keyboard: launcher key held; opening the launcher");
    std::function<void()> open;
    {
      std::lock_guard lock(g_open_mutex);
      open = g_open_launcher;
    }
    if (open) open();
  }

  // Keyboard and mouse with a menu on screen (or the launcher): the mouse leaves the camera,
  // its cursor shows (the SDK's capture released).
  void MenuMouse() {
    // The launcher over the game too (Esc held: the game's menu isn't up).
    const bool menu = rex::cvar::GetFlagByName("mnk_mouse") == "true" &&
                      (game::MenuOnScreen() || g_launcher_over_game.load(std::memory_order_relaxed));
    // The help bar: left accepts, right goes back; but the controls' page
    // lists the play's keys with the same glyphs.
    game::KeyboardPromptsOnMenu(menu && !game::ControlsPageShown());
    if (menu == menu_mouse_) return;
    menu_mouse_ = menu;
    if (!menu) menu_back_ = menu_click_ = false;
    hover_x_ = hover_y_ = -1;
    mnk::SetMouseLookActive(!menu);
    mouse_dx_ = mouse_dy_ = 0;
    look_x_ = look_y_ = 0;
  }

  // A mash prompt's button (`button` 0 A .. 3 Y; -1 none): each new press of
  // WASD presses it once (down 50 ms, up 35 ms before the next), and WASD
  // don't move the stick.
  void Mash(bool* held, int button) {
    constexpr Target kKeys[4] = {kLUp, kLLeft, kLDown, kLRight};
    constexpr Target kButtons[4] = {kA, kB, kX, kY};
    const auto now = std::chrono::steady_clock::now();
    for (int i = 0; i < 4; ++i) {
      if (button >= 0 && held[kKeys[i]] && !mash_keys_[i]) mash_queued_ = std::min(mash_queued_ + 1, 3);
      mash_keys_[i] = held[kKeys[i]];
      if (button >= 0) held[kKeys[i]] = false;
    }
    if (button < 0) {
      mash_queued_ = 0;
      mash_down_ = false;
      return;
    }
    if (mash_down_ && now >= mash_until_) {
      mash_down_ = false;
      mash_until_ = now + std::chrono::milliseconds(35);
    } else if (!mash_down_ && now >= mash_until_ && mash_queued_ > 0) {
      --mash_queued_;
      mash_down_ = true;
      mash_until_ = now + std::chrono::milliseconds(50);
    }
    if (mash_down_) held[kButtons[button]] = true;
  }

  // Keyboard and mouse: the mouse's speed as a stick's push (x right, y
  // down), added to the stick the scheme gives it.
  void MouseLook(float* mx, float* my) {
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    const float dt = std::chrono::duration<float>(now - last_poll_).count();
    last_poll_ = now;
    const float dx = mouse_dx_, dy = mouse_dy_;
    mouse_dx_ = mouse_dy_ = 0;
    if (rex::cvar::GetFlagByName("mnk_mouse") != "true") {
      look_x_ = look_y_ = 0;
      return;
    }
    if (dt <= 0.0f || dt > 0.25f) {
      look_x_ = look_y_ = 0;
      return;
    }
    // A deliberate move (~40 counts within a quarter second), not a bump
    // or the capture's first jump at startup: the keyboard and mouse play.
    travel_ = travel_ * std::exp(-dt / 0.25f) + std::abs(dx) + std::abs(dy);
    if (travel_ > 40.0f) {
      travel_ = 0;
      NoteKeyboard();
    }
    // Smoothing (off by default): over ~40 ms, so polls between mouse
    // events don't flick the stick back to the middle; off: this poll's.
    const float keep =
        rex::cvar::GetFlagByName("mnk_mouse_smoothing") == "true" ? std::exp(-dt / 0.04f) : 0.0f;
    look_x_ = look_x_ * keep + (dx / dt) * (1.0f - keep);
    look_y_ = look_y_ * keep + (dy / dt) * (1.0f - keep);
    double sensitivity = 1.0;
    try {
      sensitivity = std::stod(rex::cvar::GetFlagByName("mnk_sensitivity"));
    } catch (...) {
    }
    // 1200 pixels a second (counts, in relative mode) is a full push at 1x.
    const float scale = float(sensitivity) / 1200.0f;
    *mx = look_x_ * scale;
    *my = look_y_ * scale;
  }

  void Detach() {
    rex::ui::Window* window = window_;
    if (!window) return;
    window_ = nullptr;
    window->app_context().CallInUIThreadSynchronous([this, window] {
      window->RemoveInputListener(this);
      window->RemoveListener(this);
    });
  }

  std::unique_ptr<mnk::MnkInputDriver> inner_;
  rex::ui::Window* window_ = nullptr;
  std::mutex mutex_;
  bool down_[256] = {};
  bool focus_ = true;
  std::atomic<bool> scripted_{false};
  std::mutex last_mutex_;
  X_INPUT_GAMEPAD last_{};  // the pad last made (DebugPad)
  std::atomic<bool> menu_mouse_{false};  // the mouse points at a menu (MenuMouse)
  std::atomic<bool> menu_back_{false};
  int wheel_ = 0;  // the wheel's part of a notch (UI thread)
  std::atomic<bool> menu_click_{false};  // ...its left button pressed there   // ...its right button held: B
  int hover_x_ = -1, hover_y_ = -1;      // UI thread
  // HoverArmed (UI thread): the mouse's travel since the controller or a
  // key was last used, and whether it has been far enough.
  uint32_t hover_pads_ = 0;
  int hover_travel_ = 0;
  bool hover_armed_ = false;
  std::atomic<bool> keys_used_{false};
  // The launcher's key (TakeLauncherKey): a hold going on since hold_start_;
  // the press that opened or closed the launcher still held (latched_); a
  // tap's brief press of the same key's game bind (pulse_vk_).
  bool holding_ = false, latched_ = false;
  uint32_t pulse_vk_ = 0;
  std::chrono::steady_clock::time_point hold_start_{}, pulse_until_{};
  uint32_t packet_ = 0;
  float mouse_dx_ = 0, mouse_dy_ = 0;
  float look_x_ = 0, look_y_ = 0;
  float travel_ = 0;  // recent mouse movement (MouseLook)
  bool qte_ = false;  // a QTE prompt at the last poll
  float spin_x_ = 0, spin_y_ = 0;  // the mouse's way, smoothed, in a rotation
  // A mash: WASD's presses queued (each one the button's), the button's
  // press or let-go until when.
  bool mash_keys_[4] = {};
  int mash_queued_ = 0;
  bool mash_down_ = false;
  std::chrono::steady_clock::time_point mash_until_{};
  bool qte_blocked_[4] = {};  // IJKL held since before it (no face button)
  std::chrono::steady_clock::time_point last_poll_{};
  // The scheme in play, its sets' binds (Refresh), the set last played.
  const ControlScheme* scheme_ = nullptr;
  int set_count_ = 0;
  int set_ = -1;
  bool stale_[256] = {};  // held since before set_ came (Evaluate)
  bool held_last_[kTargetCount] = {};
  std::array<std::array<std::string, kTargetCount>, kSectionCount> bind_text_{};
  std::array<std::array<std::vector<Token>, kTargetCount>, kSectionCount> binds_{};
};

KeyboardMouseDriver* KeyboardMouseDriver::instance = nullptr;

// {flag, keyboard and mouse, keyboard only}; flags not here keep the SDK's
// default (the left stick on WASD).
struct Defaults {
  const char* flag;
  const char* mouse;
  const char* keys;
};
constexpr Defaults kDefaults[] = {
    {"keybind_a", "Space", "Space"},
    {"keybind_b", "LMB", "O"},
    {"keybind_x", "RMB", "U"},
    {"keybind_y", "E", "E"},
    {"keybind_left_shoulder", "Tab", "Tab"},
    {"keybind_right_shoulder", "Control", "Control"},
    {"keybind_left_trigger", "Q", "Q"},
    {"keybind_right_trigger", "Shift", "Shift"},
    {"keybind_lstick_press", "F", "F"},
    {"keybind_rstick_press", "MMB", "R"},
    // The mouse turns the camera; without it, IJKL (or the arrow keys) do,
    // and in a QTE IJKL are the face buttons too (GetDeviceState).
    {"keybind_rstick_up", "", "I,Up"},
    {"keybind_rstick_down", "", "K,Down"},
    {"keybind_rstick_left", "", "J,Left"},
    {"keybind_rstick_right", "", "L,Right"},
    {"keybind_dpad_up", "Up", "1"},
    {"keybind_dpad_down", "Down", "2"},
    {"keybind_dpad_left", "Left", "3"},
    {"keybind_dpad_right", "Right", "4"},
    {"keybind_start", "Return,Escape", "Return,Escape"},
    {"keybind_back", "Backspace", "Backspace"},
};

}  // namespace

std::unique_ptr<rex::input::InputDriver> CreateKeyboardMouseDriver() {
  return std::make_unique<KeyboardMouseDriver>();
}

bool TakeLauncherKey(bool launcher_open) {
  KeyboardMouseDriver* driver = KeyboardMouseDriver::instance;
  return driver && driver->TakeLauncherKey(launcher_open);
}

void SetLauncherOpener(std::function<void()> open) {
  std::lock_guard lock(g_open_mutex);
  g_open_launcher = std::move(open);
}

void SetLauncherOverGame(bool open) { g_launcher_over_game.store(open, std::memory_order_relaxed); }

void DebugKeys(const std::string& keys, bool down) {
  KeyboardMouseDriver* driver = KeyboardMouseDriver::instance;
  if (!driver) return;
  driver->DebugKey(0, false);  // the run is scripted: it plays unfocused (no key)
  std::string_view rest(keys);
  while (!rest.empty()) {
    const size_t plus = rest.find('+');
    const VirtualKey vk = rex::ui::ParseVirtualKey(rest.substr(0, plus));
    if (vk != VirtualKey::kNone) {
      // The launcher's key as its bind sees it (the window's key events).
      if (down && vk == rex::ui::ParseVirtualKey(rex::cvar::GetFlagByName("bind_launcher"))) {
        driver->TakeLauncherKey(false);
      }
      driver->DebugKey(uint32_t(vk), down);
    }
    rest = plus == std::string_view::npos ? std::string_view() : rest.substr(plus + 1);
  }
}

DebugPadState DebugPad() {
  KeyboardMouseDriver* driver = KeyboardMouseDriver::instance;
  return driver ? driver->LastPad() : DebugPadState{};
}

const char* DefaultKeys(const char* flag, bool mouse) {
  if (const char* keys = PcDefaultKeys(flag)) return keys;
  for (const Defaults& d : kDefaults) {
    if (std::string_view(d.flag) == flag) return mouse ? d.mouse : d.keys;
  }
  return nullptr;
}

}  // namespace asura::input
