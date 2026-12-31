#include "key_event_pad.h"
#include "pad_remap.h"

#include <atomic>
#include <cstring>

#ifdef __ANDROID__
#include <jni.h>
#endif

#include <rex/input/input_driver.h>

namespace asura::input {

using namespace rex::input;
using rex::X_RESULT;
using rex::X_STATUS;

namespace {

constexpr uint32_t kGuide = 1u << kPadControlCount;
std::atomic<uint32_t> g_controls{0};
std::atomic<bool> g_enabled{true};

#ifdef __ANDROID__
class KeyEventPadDriver final : public InputDriver {
 public:
  KeyEventPadDriver() : InputDriver(nullptr, 0) {}
  X_STATUS Setup() override { return X_STATUS_SUCCESS; }
  void EnumerateDevices(std::vector<DeviceInfo>& out) override {
    // Listed once used: until then it isn't there.
    if (!used_) return;
    DeviceInfo info;
    info.id = kDevice;
    info.name = "Controller (key events)";
    out.push_back(info);
  }
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out) override {
    if (id != kDevice) return X_ERROR_DEVICE_NOT_CONNECTED;
    if (!out) return X_ERROR_SUCCESS;
    const uint32_t controls = g_controls.load(std::memory_order_relaxed);
    if (controls != last_) {
      last_ = controls;
      ++packet_;
    }
    std::memset(out, 0, sizeof(*out));
    out->packet_number = packet_;
    X_INPUT_GAMEPAD& pad = out->gamepad;
    uint16_t buttons = (controls & kGuide) ? X_INPUT_GAMEPAD_GUIDE : 0;
    for (int c = 0; c < kPadControlCount; ++c) {
      if (controls & (1u << c)) buttons = uint16_t(buttons | PadControlBit(c));
    }
    pad.buttons = buttons;
    pad.left_trigger = (controls & (1u << kPadLT)) ? 255 : 0;
    pad.right_trigger = (controls & (1u << kPadRT)) ? 255 : 0;
    return X_ERROR_SUCCESS;
  }
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t, X_INPUT_CAPABILITIES* caps) override {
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
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION*) override {
    return id == kDevice ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
  }
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t, X_INPUT_KEYSTROKE*) override {
    return id == kDevice ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
  }

  static std::atomic<bool> used_;

 private:
  static constexpr auto kDevice = static_cast<DeviceId>(0x4B455950);  // 'KEYP'
  uint32_t last_ = ~0u;
  uint32_t packet_ = 0;
};
std::atomic<bool> KeyEventPadDriver::used_{false};
#endif

}  // namespace

void SetKeyEventPad(uint32_t controls) {
  g_controls.store(controls & (((1u << kPadControlCount) - 1) | kGuide), std::memory_order_relaxed);
#ifdef __ANDROID__
  if (controls) KeyEventPadDriver::used_ = true;
#endif
}

void SetKeyEventPadsEnabled(bool enabled) { g_enabled = enabled; }

std::unique_ptr<InputDriver> CreateKeyEventPadDriver() {
#ifdef __ANDROID__
  if (!g_enabled) return nullptr;
  return std::make_unique<KeyEventPadDriver>();
#else
  return nullptr;
#endif
}

}  // namespace asura::input

#ifdef __ANDROID__
// GameActivity.nativeKeyPad: the buttons held on a controller Android lists
// only as a keyboard (bit = PadControl, 16 = Guide).
extern "C" JNIEXPORT void JNICALL Java_org_asurawrath_recompiled_GameActivity_nativeKeyPad(
    JNIEnv*, jclass, jint controls) {
  asura::input::SetKeyEventPad(uint32_t(controls));
}
#endif
