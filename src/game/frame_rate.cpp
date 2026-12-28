#include "frame_rate.h"


#include "aim_shot.h"
#include "camera.h"
#include "cutscene_bars.h"
#include "script_frame_scale.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>

#include <rex/audio/audio_system.h>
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

std::atomic<int> g_cap{30};
std::atomic<PPCFunc*> g_original{nullptr};
std::thread g_installer;
std::atomic<bool> g_stop{false};
rex::Runtime* g_runtime = nullptr;

// SetGamePaused: the reasons (bit = PauseReason), set under g_pause_mutex
// (read without it on each frame).
std::mutex g_pause_mutex;
std::condition_variable g_pause_changed;
std::atomic<uint32_t> g_paused{0};

// On the engine's thread, at the start of a frame (no lock of the game's is
// held there): while the menu is open, or the game is in the background
// (Enhancements' pause_background), the loop waits here, so the game, its
// rendering thread (no new frames to draw) and the GPU stop, and the audio
// pauses with it. True if it waited.
bool WaitWhilePaused() {
  const uint32_t reasons = g_paused.load(std::memory_order_relaxed);
  if (!reasons) return false;
  using Clock = std::chrono::steady_clock;
  auto* audio = g_runtime ? dynamic_cast<rex::audio::AudioSystem*>(g_runtime->audio_system()) : nullptr;
  const bool pause_audio = audio && !audio->is_paused();
  if (pause_audio) audio->Pause();
  REXLOG_INFO("Game paused ({})",
              reasons & uint32_t(PauseReason::kMenu) ? "the menu is open" : "in the background");
  const Clock::time_point start = Clock::now();
  {
    std::unique_lock lock(g_pause_mutex);
    g_pause_changed.wait(lock, [] { return !g_paused.load() || g_stop.load(); });
  }
  if (pause_audio) audio->Resume();
  REXLOG_INFO("Game resumed after {:.1f} s",
              std::chrono::duration<double>(Clock::now() - start).count());
  return true;
}

// FLOAT GetMaxTickRate(FLOAT DeltaTime, ...): the rate the loop waits for, 0
// = don't wait. The original smooths the frame rate between the config's
// Min/MaxSmoothedFrameRate; with another cap the chosen rate is returned
// whenever the original asks for a wait at all.
void GetMaxTickRateHook(PPCContext& ctx, uint8_t* base) {
  using Clock = std::chrono::steady_clock;
  // The engine counts the pause into its next frame's time; the script
  // steps skip that frame.
  static Clock::time_point last_frame;
  if (WaitWhilePaused()) last_frame = {};
  const int cap = g_cap.load(std::memory_order_relaxed);
  // The frame's length, for the script steps made for 30 fps: the time since
  // the last call (once per frame). Not DeltaTime: the loop passes the time
  // the frame took before its wait, a fraction of the frame on a fast PC.
  const Clock::time_point frame = Clock::now();
  if (last_frame != Clock::time_point{}) {
    SetScriptFrameTime(std::chrono::duration<double>(frame - last_frame).count(), cap != 30);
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

void SetGamePaused(PauseReason reason, bool paused) {
  {
    std::lock_guard lock(g_pause_mutex);
    const uint32_t was = g_paused.load();
    const uint32_t now = paused ? was | uint32_t(reason) : was & ~uint32_t(reason);
    if (now == was) return;
    g_paused = now;
  }
  g_pause_changed.notify_all();
}

void StartFrameRateHook(rex::Runtime* runtime) {
  if (!runtime || g_installer.joinable()) return;
  g_runtime = runtime;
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
        StartAimShotWatch(runtime);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  });
}

void StopFrameRateHook() {
  {
    std::lock_guard lock(g_pause_mutex);
    g_stop = true;
    g_paused = 0;
  }
  g_pause_changed.notify_all();
  if (g_installer.joinable()) g_installer.join();
}

}  // namespace asura::game
