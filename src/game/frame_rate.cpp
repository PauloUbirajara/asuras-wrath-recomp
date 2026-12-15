#include "frame_rate.h"

#include "camera.h"
#include "cutscene_bars.h"
#include "script_frame_scale.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <thread>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/xmemory.h>
#include <rex/types.h>

namespace asura::game {
namespace {

constexpr uint32_t kGEngine = 0x83295F20;            // UEngine* GEngine
constexpr uint32_t kGetMaxTickRateSlot = 308;        // vtable byte offset
constexpr uint32_t kGDeltaTime = 0x832086D8;         // double GDeltaTime

std::atomic<int> g_cap{30};
std::atomic<PPCFunc*> g_original{nullptr};
std::thread g_installer;
std::atomic<bool> g_stop{false};

// ASURA_FRAME_PACING=1: every 5 s, the spread of the engine's frame steps
// (GDeltaTime)
// (uneven frames show as motion that jumps back and forth against the camera).
void NotePacing(double seconds) {
  static const bool enabled = [] {
    const char* v = std::getenv("ASURA_FRAME_PACING");
    return v && *v && *v != '0';
  }();
  if (!enabled) return;
  static std::vector<double> times;
  static double total = 0.0, last = 0.0, swing = 0.0;
  times.push_back(seconds * 1000.0);
  if (last > 0.0) swing += std::abs(seconds - last) * 1000.0;
  last = seconds;
  total += seconds;
  if (total < 5.0) return;
  std::vector<double> sorted = times;
  std::sort(sorted.begin(), sorted.end());
  auto at = [&](double q) { return sorted[size_t(q * double(sorted.size() - 1))]; };
  REXLOG_INFO(
      "Frame pacing: {} frames, ms p1 {:.1f} p10 {:.1f} p50 {:.1f} p90 {:.1f} p99 {:.1f} max {:.1f}; "
      "mean change frame to frame {:.2f} ms",
      sorted.size(), at(0.01), at(0.10), at(0.50), at(0.90), at(0.99), sorted.back(),
      swing / double(sorted.size()));
  times.clear();
  total = swing = 0.0;
}

// FLOAT GetMaxTickRate(FLOAT DeltaTime, ...): the rate the loop waits for, 0
// = don't wait. The original smooths the frame rate between the config's
// Min/MaxSmoothedFrameRate; with another cap the chosen rate is returned
// whenever the original asks for a wait at all.
void GetMaxTickRateHook(PPCContext& ctx, uint8_t* base) {
  using Clock = std::chrono::steady_clock;
  const int cap = g_cap.load(std::memory_order_relaxed);
  // The frame's length, for the script steps made for 30 fps: the time since
  // the last call (once per frame). Not DeltaTime: the loop passes the time
  // the frame took before its wait, a fraction of the frame on a fast PC.
  static Clock::time_point last_frame;
  const Clock::time_point frame = Clock::now();
  if (last_frame != Clock::time_point{}) {
    const double seconds = std::chrono::duration<double>(frame - last_frame).count();
    SetScriptFrameTime(seconds, cap != 30);
    // GDeltaTime (FEngineLoop::Tick, sub_8248CC80): this frame's engine step.
    uint64_t raw;
    std::memcpy(&raw, base + kGDeltaTime, sizeof(raw));
    raw = rex::byte_swap(raw);
    double engine_delta;
    std::memcpy(&engine_delta, &raw, sizeof(raw));
    NotePacing(engine_delta);
  }
  last_frame = frame;
  if (PPCFunc* original = g_original.load()) original(ctx, base);
  const double asked = ctx.f1.f64;
  if (cap != 30 && asked > 0.0) ctx.f1.f64 = cap > 0 ? double(cap) : 0.0;
  // What the game asks for and what it gets, on a change (at most every 2 s).
  static Clock::time_point last_log;
  static int last_asked = -1, last_used = -1;
  const int asked_fps = int(asked + 0.5), used_fps = int(ctx.f1.f64 + 0.5);
  if (asked_fps == last_asked && used_fps == last_used) return;
  const Clock::time_point now = Clock::now();
  if (now - last_log < std::chrono::seconds(2)) return;
  REXLOG_INFO("Frame rate limit: the game asks for {} fps (0 = no wait), using {}", asked_fps,
              used_fps);
  last_log = now;
  last_asked = asked_fps;
  last_used = used_fps;
}

uint32_t LoadGuest32(rex::memory::Memory* memory, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, memory->TranslateVirtual(address), sizeof(value));
  return rex::byte_swap(value);
}

}  // namespace

void SetFrameRateCap(int fps) {
  const int cap = fps <= 0 ? 0 : fps;
  if (g_cap.exchange(cap) != cap) {
    REXLOG_INFO("Frame rate limit: {}", cap ? std::to_string(cap) + " fps" : "unlimited");
  }
}

void StartFrameRateHook(rex::Runtime* runtime) {
  if (!runtime || g_installer.joinable()) return;
  auto* memory = runtime->memory();
  auto* dispatcher = runtime->function_dispatcher();
  if (!memory || !dispatcher) return;
  g_stop = false;
  g_installer = std::thread([runtime, memory, dispatcher] {
    // GEngine is created during the engine's start (a few seconds in).
    while (!g_stop) {
      const uint32_t engine = LoadGuest32(memory, kGEngine);
      const uint32_t vtable = engine ? LoadGuest32(memory, engine) : 0;
      const uint32_t function = vtable ? LoadGuest32(memory, vtable + kGetMaxTickRateSlot) : 0;
      if (function) {
        PPCFunc* original = dispatcher->GetFunction(function);
        if (!original) {
          REXLOG_WARN("Frame rate limit: GetMaxTickRate at {:08X} isn't recompiled code", function);
          return;
        }
        g_original = original;
        dispatcher->SetFunction(function, &GetMaxTickRateHook);
        REXLOG_INFO("Frame rate limit: hooked GetMaxTickRate at {:08X} (GEngine {:08X})", function,
                    engine);
        StartScriptFrameScale(runtime);
        StartCutsceneBars(runtime);
        StartCameraHooks(runtime);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  });
}

void StopFrameRateHook() {
  g_stop = true;
  if (g_installer.joinable()) g_installer.join();
}

}  // namespace asura::game
