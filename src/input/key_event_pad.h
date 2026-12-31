#pragma once
// A controller seen only through key events: Android lists some Bluetooth
// pads ("E-5 Keyboard" and other cheap ones) as keyboards, so SDL takes them
// as keyboards and their buttons never reach its pads. GameActivity sends
// their gamepad keys here (nativeKeyPad); this driver reports them as a pad,
// raw, for pad_remap.cpp to wrap like the SDL one (remap, Turbo, menu combo).

#include <cstdint>
#include <memory>

namespace rex::input {
class InputDriver;
}

namespace asura::input {

// Launcher.cfg pad_backend: Automatic uses them, SDL doesn't (at start).
void SetKeyEventPadsEnabled(bool enabled);

// The controls held: bit = PadControl, bit 16 = Guide.
void SetKeyEventPad(uint32_t controls);

// Android with them enabled (nullptr otherwise).
std::unique_ptr<rex::input::InputDriver> CreateKeyEventPadDriver();

}  // namespace asura::input
