#pragma once
// Controller button remapping, set from the launcher (Controls > Controller).
//
// The game's input system is built by CreateInputSystem (passed to the SDK in
// OnPreSetup): the SDK's own drivers, with each pad backend (SDL, or XInput
// with input_backend=xinput on Windows; Android's key-event pads,
// key_event_pad.h) wrapped so its pads go through the remap. The keyboard
// has its own bindings (keybind_* flags) and is not remapped. Stick deadzones are the SDK's
// left/right_stick_deadzone_percentage flags.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <rex/input/input.h>

namespace rex::system {
class IInputSystem;
}

namespace asura::input {

// Pad controls in the Xbox layout (what the SDL driver reports).
enum PadControl : uint8_t {
  kPadA, kPadB, kPadX, kPadY,
  kPadLB, kPadRB, kPadLT, kPadRT,
  kPadBack, kPadStart, kPadLS, kPadRS,
  kPadUp, kPadDown, kPadLeft, kPadRight,
  kPadControlCount
};

// source[target]: the physical control that acts as `target`.
using PadMap = std::array<uint8_t, kPadControlCount>;

PadMap IdentityPadMap();
// Short config names ("a", "lb", "lt", "back", "up", ...).
const char* PadControlName(int control);
int PadControlFromName(std::string_view name);  // -1 if unknown

void SetPadMap(const PadMap& map);
// Controller vibration strength in percent (0 = off, 100 = as the game asks).
void SetVibrationStrength(int percent);
// Turbo: while a control in `mask` (bit = PadControl, after the remap) is
// held, the game sees it pressed and released about 12 times a second.
void SetTurboControls(uint32_t mask);
PadMap GetPadMap();

// Menu button: controller buttons (X_INPUT_GAMEPAD_* bits, Guide included)
// that, held together, open the in-game menu (launcher.cfg menu_button=,
// e.g. "back+start"; empty = none). Read from the pad before the remap;
// while held they don't reach the game.
void SetMenuButtons(uint16_t buttons);
// "guide", "back+start", ...: PadControlName's names joined by '+'.
std::string MenuButtonsName(uint16_t buttons);
uint16_t MenuButtonsFromName(std::string_view name);
// The menu button choices offered before any rebinding (none first).
constexpr uint16_t kMenuPresets[] = {0, 0x0400 /* guide */, 0x0020 | 0x0010 /* back+start */,
                                     0x0040 | 0x0080 /* ls+rs */};
// The XInput button bit of a pad control (0 for the triggers).
uint16_t PadControlBit(int control);
void SetMenuButtonHandler(std::function<void()> handler);
// Trace button: the same for "trace the next frame" (launcher.cfg
// trace_button=; the launcher's default is back+start).
void SetTraceButtons(uint16_t buttons);
void SetTraceButtonHandler(std::function<void()> handler);

// Whether `control` is down on `pad` (triggers past the XInput threshold).
bool PadDown(const rex::input::X_INPUT_GAMEPAD& pad, int control);
// Rewrites the buttons and triggers of `pad` through `map`.
void RemapPad(rex::input::X_INPUT_GAMEPAD& pad, const PadMap& map);

std::unique_ptr<rex::system::IInputSystem> CreateInputSystem(bool tool_mode);

// Android's touch controls (TouchControlsView.kt): a synthetic pad fed with
// the controls held (bit = PadControl) and the sticks (-1..1, up positive).
void SetTouchPad(uint32_t controls, float lx, float ly, float rx, float ry);
// A press of `control` on the touch pad for about 0.12 s, as the game sees it
// (not remapped): the menu gestures (menu_gestures.h).
void PressTouchControl(int control);
// Those presses going on, as pad buttons (and the triggers, 255 or 0): for
// the keyboard's pad to play them where the touch pad isn't (the desktop:
// the mouse's menu hover and clicks press Up/Down and A through them).
uint16_t TouchPulseButtons(uint8_t* left_trigger, uint8_t* right_trigger);
// The touch pad is in use: on Android, and on the desktop with
// ASURA_MENU_GESTURES=1 (for testing).
bool TouchPadWanted();
// While the game's own menu is open the controls hide (it takes touches).
void SetTouchControlsSuspended(bool suspended);
bool TouchControlsSuspended();
// Controls > Touch: taps and swipes drive the game's menus, the touch
// controls hiding there (off by default: they stay and drive them).
void SetTouchMenus(bool on);
bool TouchMenus();
// A real controller was used in the last moments (not the touch controls):
// it goes before touches on the menus.
bool ControllerInUse();

// The in-game menu is open: the controllers drive it (the launcher reads
// them itself), so the game sees them idle. When it closes, buttons still
// held (the A that pressed Resume) stay hidden until released.
void SetPadsToMenu(bool menu);

}  // namespace asura::input
