#pragma once
// Debug: a scripted gamepad, so test runs can reach menus and scenes without a
// person at the controls.
//
//   ASURA_INPUT_SCRIPT="12:A,15:START,20.5:DOWN,21:A,90:TRACE"
//
// Each entry is <seconds since the driver was added>:<action>. A button action
// presses it for 0.15 s: A B X Y START BACK UP DOWN LEFT RIGHT LB RB LT RT
// LS RS. TAP<x>/<y>: a tap on the game's menus at x%, y% of the picture;
// SWIPEUP/DOWN/LEFT/RIGHT, HOLD: menu gestures (ASURA_MENU_GESTURES=1). LSUP<n>: left stick pushed up n% for 3 s. TRACE touches $MANTRA_TRACE_TRIGGER (the renderer traces the next
// frame). The device is synthetic, so it drives player 1 alongside any real pad.

#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <rex/input/input_driver.h>

#include "../game/scaleform_pointer.h"
#include "../input/active_device.h"
#include "../input/menu_gestures.h"
#include "../input/keyboard_mouse.h"
#include <rex/logging.h>

namespace asura::debug {

using namespace rex;         // X_STATUS, X_RESULT, X_ERROR_*
using namespace rex::input;  // X_INPUT_*

class ScriptInputDriver : public rex::input::InputDriver {
 public:
  // nullptr if ASURA_INPUT_SCRIPT is unset or empty.
  static std::unique_ptr<ScriptInputDriver> FromEnvironment() {
    const char* script = std::getenv("ASURA_INPUT_SCRIPT");
    if (!script || !*script) return nullptr;
    auto driver = std::unique_ptr<ScriptInputDriver>(new ScriptInputDriver());
    std::string text(script);
    size_t at = 0;
    while (at <= text.size()) {
      const size_t end = std::min(text.find(',', at), text.size());
      const std::string item = text.substr(at, end - at);
      at = end + 1;
      const size_t colon = item.find(':');
      if (colon == std::string::npos) continue;
      Event event;
      event.time = std::strtod(item.c_str(), nullptr);
      event.action = item.substr(colon + 1);
      event.buttons = Buttons(event.action);
      event.trigger = event.action == "LT" ? 1 : event.action == "RT" ? 2 : 0;
      // RSLEFT / RSRIGHT: right stick fully left / right (camera turns).
      event.stick = event.action == "RSLEFT" ? -32767 : event.action == "RSRIGHT" ? 32767 : 0;
      if (event.action.rfind("LSUP", 0) == 0) {
        event.left_y = int(32767 * std::strtod(event.action.c_str() + 4, nullptr) / 100);
        event.seconds = 3;
      }
      // LSLEFT<n> / LSRIGHT<n>: left stick n% left / right for 3 s (a reticle).
      if (event.action.rfind("LSLEFT", 0) == 0 || event.action.rfind("LSRIGHT", 0) == 0) {
        const bool left = event.action[2] == 'L';
        const double percent = std::strtod(event.action.c_str() + (left ? 6 : 7), nullptr);
        event.left_x = int(32767 * (percent ? percent : 100) / 100) * (left ? -1 : 1);
        event.seconds = 3;
      }
      // TAP<x>/<y>: a tap on the game's picture, x and y in % (TAP50/40).
      if (event.action.rfind("TAP", 0) == 0) {
        char* rest = nullptr;
        event.tap_x = std::strtod(event.action.c_str() + 3, &rest) / 100.0;
        event.tap_y = rest && *rest == '/' ? std::strtod(rest + 1, nullptr) / 100.0 : 0.5;
      }
      const bool gesture = event.action.rfind("TAP", 0) == 0 || event.action.rfind("SWIPE", 0) == 0 ||
                           event.action == "HOLD" || event.action.rfind("KEY", 0) == 0;
      if (!event.buttons && !event.trigger && !event.stick && !event.left_y && !event.left_x &&
          event.action != "TRACE" && !gesture) {
        REXLOG_WARN("ASURA_INPUT_SCRIPT: unknown action '{}'", event.action);
        continue;
      }
      driver->events_.push_back(event);
    }
    REXLOG_INFO("ASURA_INPUT_SCRIPT: {} events", driver->events_.size());
    return driver;
  }

  X_STATUS Setup() override {
    start_ = std::chrono::steady_clock::now();
    return X_STATUS_SUCCESS;
  }

  void EnumerateDevices(std::vector<rex::input::DeviceInfo>& out) override {
    rex::input::DeviceInfo info;
    info.id = kDevice;
    info.name = "Script";
    info.synthetic = true;
    out.push_back(info);
  }

  X_RESULT GetDeviceState(rex::input::DeviceId id, X_INPUT_STATE* out) override {
    if (id != kDevice) return X_ERROR_DEVICE_NOT_CONNECTED;
    const double now =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
    uint16_t buttons = 0;
    uint8_t lt = 0, rt = 0;
    int16_t rx = 0, ly = 0, lx = 0;
    for (Event& e : events_) {
      if (now < e.time) continue;
      if (e.action.rfind("TAP", 0) == 0) {
        if (!e.done) {
          e.done = true;
          Gesture(e.tap_x * 1280, e.tap_y * 720, e.tap_x * 1280, e.tap_y * 720, false);
          REXLOG_INFO("ASURA_INPUT_SCRIPT: tap at {:.0f}%, {:.0f}%", e.tap_x * 100, e.tap_y * 100);
        }
        continue;
      }
      // KEY<keys>: keys held together for 0.3 s (KEYShift+W), or <ms> with
      // KEY<keys>/<ms>, as typed in the window (input/keyboard_mouse.h;
      // needs the keyboard on).
      if (e.action.rfind("KEY", 0) == 0) {
        if (!e.done) {
          e.done = true;
          std::string keys = e.action.substr(3);
          int ms = 300;
          if (const size_t slash = keys.find('/'); slash != std::string::npos) {
            ms = std::max(1, std::atoi(keys.c_str() + slash + 1));
            keys.resize(slash);
          }
          asura::input::DebugKeys(keys, true);
          std::thread([keys, ms] {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            asura::input::DebugKeys(keys, false);
          }).detach();
          REXLOG_INFO("ASURA_INPUT_SCRIPT: keys {}", keys);
        }
        continue;
      }
      // SWIPEUP / SWIPEDOWN / SWIPELEFT / SWIPERIGHT, HOLD (a long press):
      // the menu gestures (input/menu_gestures.h), mid-screen.
      if (e.action.rfind("SWIPE", 0) == 0 || e.action == "HOLD") {
        if (!e.done) {
          e.done = true;
          const std::string dir = e.action.size() > 5 ? e.action.substr(5) : std::string();
          const float dx = dir == "LEFT" ? -100.0f : dir == "RIGHT" ? 100.0f : 0.0f;
          const float dy = dir == "UP" ? -100.0f : dir == "DOWN" ? 100.0f : 0.0f;
          Gesture(640, 360, 640 + dx, 360 + dy, e.action == "HOLD");
          REXLOG_INFO("ASURA_INPUT_SCRIPT: {}", e.action);
        }
        continue;
      }
      if (e.action == "TRACE") {
        if (!e.done) {
          e.done = true;
          if (const char* trigger = std::getenv("MANTRA_TRACE_TRIGGER"); trigger && *trigger) {
            std::ofstream(trigger).put('\n');
            REXLOG_INFO("ASURA_INPUT_SCRIPT: trace at {:.1f} s", now);
          }
        }
        continue;
      }
      if (now < e.time + (e.seconds ? e.seconds : kPressSeconds)) {
        if (e.left_y) ly = int16_t(e.left_y);
        if (e.left_x) lx = int16_t(e.left_x);
        buttons |= e.buttons;
        if (e.trigger == 1) lt = 0xFF;
        if (e.trigger == 2) rt = 0xFF;
        if (e.stick) rx = int16_t(e.stick);
      }
    }
    if (out) {
      std::memset(out, 0, sizeof(*out));
      // A new packet number whenever the state changes.
      const uint64_t state =
          buttons | uint64_t(lt) << 16 | uint64_t(rt) << 24 | uint64_t(uint16_t(rx)) << 32 |
          uint64_t(uint16_t(ly)) << 48 ^ uint64_t(uint16_t(lx)) << 40;
      if (state != last_state_) {
        last_state_ = state;
        ++packet_;
      }
      // Scripted pad presses count as the controller (the prompts follow).
      if (buttons || lt > 64 || rt > 64) {
        asura::input::NoteInputDevice(asura::input::InputDevice::kController);
      }
      out->packet_number = packet_;
      out->gamepad.buttons = buttons;
      out->gamepad.left_trigger = lt;
      out->gamepad.right_trigger = rt;
      out->gamepad.thumb_rx = rx;
      out->gamepad.thumb_ly = ly;
      out->gamepad.thumb_lx = lx;
    }
    return X_ERROR_SUCCESS;
  }

  X_RESULT GetDeviceCapabilities(rex::input::DeviceId id, uint32_t,
                                 X_INPUT_CAPABILITIES* caps) override {
    if (id != kDevice) return X_ERROR_DEVICE_NOT_CONNECTED;
    if (caps) {
      std::memset(caps, 0, sizeof(*caps));
      caps->type = 0x01;
      caps->sub_type = 0x01;
      caps->gamepad.buttons = 0xFFFF;
      caps->gamepad.left_trigger = 0xFF;
      caps->gamepad.right_trigger = 0xFF;
    }
    return X_ERROR_SUCCESS;
  }

  X_RESULT SetDeviceVibration(rex::input::DeviceId id, X_INPUT_VIBRATION*) override {
    return id == kDevice ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
  }

  X_RESULT GetDeviceKeystroke(rex::input::DeviceId id, uint32_t, X_INPUT_KEYSTROKE*) override {
    return id == kDevice ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
  }

 private:
  // A finger down at (x0, y0), moved to (x1, y1), up (after 0.6 s if `hold`),
  // in a 1280x720 window.
  static void Gesture(float x0, float y0, float x1, float y1, bool hold) {
    using asura::input::GestureAction;
    asura::input::MenuGesture(GestureAction::kDown, x0, y0, 1280, 720);
    asura::input::MenuGesture(GestureAction::kMove, x1, y1, 1280, 720);
    if (!hold) {
      asura::input::MenuGesture(GestureAction::kUp, x1, y1, 1280, 720);
      return;
    }
    // Released later, off the game's thread (this runs in its input poll).
    std::thread([x1, y1] {
      std::this_thread::sleep_for(std::chrono::milliseconds(600));
      asura::input::MenuGesture(GestureAction::kUp, x1, y1, 1280, 720);
    }).detach();
  }
  struct Event {
    double time = 0;
    std::string action;
    uint16_t buttons = 0;
    int trigger = 0;
    int stick = 0;
    int left_y = 0;
    int left_x = 0;
    double seconds = 0;
    double tap_x = 0, tap_y = 0;  // TAP
    bool done = false;
  };
  static constexpr double kPressSeconds = 0.15;
  static constexpr auto kDevice = static_cast<rex::input::DeviceId>(0x53435249);  // 'SCRI'

  ScriptInputDriver() : InputDriver(nullptr, 0) {}

  static uint16_t Buttons(const std::string& a) {
    static const struct {
      const char* name;
      uint16_t bits;
    } kNames[] = {{"A", X_INPUT_GAMEPAD_A},
                  {"B", X_INPUT_GAMEPAD_B},
                  {"X", X_INPUT_GAMEPAD_X},
                  {"Y", X_INPUT_GAMEPAD_Y},
                  {"START", X_INPUT_GAMEPAD_START},
                  {"BACK", X_INPUT_GAMEPAD_BACK},
                  {"UP", X_INPUT_GAMEPAD_DPAD_UP},
                  {"DOWN", X_INPUT_GAMEPAD_DPAD_DOWN},
                  {"LEFT", X_INPUT_GAMEPAD_DPAD_LEFT},
                  {"RIGHT", X_INPUT_GAMEPAD_DPAD_RIGHT},
                  {"LB", X_INPUT_GAMEPAD_LEFT_SHOULDER},
                  {"RB", X_INPUT_GAMEPAD_RIGHT_SHOULDER},
                  {"LS", X_INPUT_GAMEPAD_LEFT_THUMB},
                  {"RS", X_INPUT_GAMEPAD_RIGHT_THUMB}};
    for (const auto& n : kNames) {
      if (a == n.name) return n.bits;
    }
    return 0;
  }

  std::vector<Event> events_;
  std::chrono::steady_clock::time_point start_;
  uint64_t last_state_ = 0;
  uint32_t packet_ = 0;
};

}  // namespace asura::debug
