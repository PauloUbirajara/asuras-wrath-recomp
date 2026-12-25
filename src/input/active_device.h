#pragma once
// The device the player used last (active_device.cpp): a controller (or the
// touch controls) or the keyboard and mouse. The game's button prompts follow
// it (keyboard keys or controller buttons).
#include <cstdint>

namespace asura::input {

enum class InputDevice : uint8_t { kController, kKeyboard };

// From the drivers, on any press (or a stick pushed past a third).
void NoteInputDevice(InputDevice device);
InputDevice LastInputDevice();
// Goes up at each controller use (each NoteInputDevice(kController)).
uint32_t ControllerUses();
// Goes up each time the device changes.
uint32_t InputDeviceChanges();
// Called on each change (from the thread that noticed it); one listener.
void SetInputDeviceListener(void (*listener)(InputDevice));

}  // namespace asura::input
