// The device the player used last (active_device.h).
#include "active_device.h"

#include <atomic>

#include <rex/logging.h>

namespace asura::input {
namespace {
std::atomic<InputDevice> g_device{InputDevice::kController};
std::atomic<uint32_t> g_changes{0};
std::atomic<void (*)(InputDevice)> g_listener{nullptr};
std::atomic<uint32_t> g_controller_uses{0};
}  // namespace

void NoteInputDevice(InputDevice device) {
  if (device == InputDevice::kController) g_controller_uses.fetch_add(1, std::memory_order_relaxed);
  if (g_device.exchange(device, std::memory_order_relaxed) == device) return;
  g_changes.fetch_add(1, std::memory_order_relaxed);
  REXLOG_DEBUG("Input device: {}", device == InputDevice::kKeyboard ? "keyboard" : "controller");
  if (auto listener = g_listener.load(std::memory_order_acquire)) listener(device);
}

void SetInputDeviceListener(void (*listener)(InputDevice)) {
  g_listener.store(listener, std::memory_order_release);
}

InputDevice LastInputDevice() { return g_device.load(std::memory_order_relaxed); }

uint32_t ControllerUses() { return g_controller_uses.load(std::memory_order_relaxed); }

uint32_t InputDeviceChanges() { return g_changes.load(std::memory_order_relaxed); }

}  // namespace asura::input
