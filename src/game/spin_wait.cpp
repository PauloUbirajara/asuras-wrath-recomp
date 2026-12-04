// The game's GPU waits: D3D's spin-wait step (sub_8299ECB8), called once per
// turn by the device's fence waits, returns 1 to keep waiting (0 after 5 s
// without progress: a GPU hang); on the 360 its db16cyc instructions pause
// the hardware thread, recompiled they are no-ops. And the render thread's
// query wait (sub_828D1480) calls the query's GetData (sub_8299FAE8, 1 while
// the GPU hasn't reached it) back to back with no pause at all. Either way
// the waiting thread spins a CPU core flat out. On a phone that core is
// one of the two fast ones the game threads need, and the heat throttles
// the rest.
//
// Here a wait backs off once it goes on: the first turns yield (a result due
// in microseconds isn't delayed), then each turn sleeps briefly. The GPU work
// it waits for takes milliseconds, so ~100 us more latency is invisible.
// ASURA_SPIN_WAIT=spin keeps the game's busy loop.

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

namespace {

bool BackOff() {
  static const bool on = [] {
    const char* env = std::getenv("ASURA_SPIN_WAIT");
    return !env || std::strcmp(env, "spin") != 0;
  }();
  return on;
}

// One turn of a wait that goes on. One wait is a run of turns on this thread
// less than 1 ms apart (a one-off poll never gets past the first yield).
void WaitTurn() {
  using Clock = std::chrono::steady_clock;
  thread_local Clock::time_point last;
  thread_local uint32_t turns = 0;
  const Clock::time_point now = Clock::now();
  turns = now - last < std::chrono::milliseconds(1) ? turns + 1 : 0;
  if (turns < 64) {
    std::this_thread::yield();
  } else {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  last = Clock::now();
}

}  // namespace

extern "C" void __imp__sub_8299ECB8(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_8299ECB8) {
  __imp__sub_8299ECB8(ctx, base);
  if (BackOff() && ctx.r3.u32 == 1) {
    WaitTurn();
  }
}

// GetData returns S_FALSE (1) while the query is pending.
extern "C" void __imp__sub_8299FAE8(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_8299FAE8) {
  __imp__sub_8299FAE8(ctx, base);
  if (BackOff() && ctx.r3.u32 == 1) {
    WaitTurn();
  }
}
