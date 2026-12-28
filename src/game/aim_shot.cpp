// The fights' over-the-shoulder aim (aim_shot.h).
//
// BCPlayerController.GetAimShotCamereRotationFramePoint runs each tick while
// the aim moves the sight (only then: AimShotAimingCtrl calls it after
// CanAimShotAimingCtrl, which needs the aim's attack, 24, at its first step
// and the player on the ground). Its first FClamp is seen by wrapping that
// native (GNatives[246]); the function is known by its bytecode.
#include "aim_shot.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>

#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/types.h>

namespace asura::game {
namespace {

#include "aim_shot_site.inc"

constexpr uint32_t kGNatives = 0x8323ADE8;    // Native GNatives[]
constexpr uint32_t kFrameNode = 16;           // FFrame: UStruct* Node
constexpr uint32_t kFrameCode = 24;           //         BYTE* Code
constexpr uint32_t kStructScriptData = 0x4C;  // UStruct: TArray<BYTE> Script
constexpr uint32_t kStructScriptNum = 0x50;

struct Watched {
  uint32_t size;
  const uint8_t* bytes;
  const uint8_t* mask;
  uint32_t site;
  const char* name;
  std::atomic<uint32_t> node{0};  // its UFunction, once matched
};
Watched g_frame{kAimFrameSize, kAimFrameBytes, kAimFrameMask, kAimFrameSite, "the aim's"};
Watched g_speed{kAimSpeedSize, kAimSpeedBytes, kAimSpeedMask, kAimSpeedSite, "the sight's speed"};

PPCFunc* g_clamp = nullptr;
PPCFunc* g_multiply = nullptr;
std::atomic<int64_t> g_seen{0};   // steady_clock ticks
std::atomic<int64_t> g_mouse{0};  // the mouse moved the sight (AimShotMouse)

uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, 4);
  return rex::byte_swap(value);
}
void StoreFloat(uint8_t* base, uint32_t address, float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  bits = rex::byte_swap(bits);
  std::memcpy(base + address, &bits, 4);
}
float LoadFloat(uint8_t* base, uint32_t address) {
  uint32_t bits = Load32(base, address);
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}

int64_t Now() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
bool Recent(const std::atomic<int64_t>& at, int ms) {
  const int64_t t = at.load(std::memory_order_relaxed);
  return t && Now() - t < std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::milliseconds(ms))
                              .count();
}

// The op just read (at Code - 1) is the watched function's site.
bool AtSite(uint8_t* base, uint32_t frame, Watched& w) {
  const uint32_t node = Load32(base, frame + kFrameNode);
  if (!node || Load32(base, node + kStructScriptNum) != w.size) return false;
  const uint32_t data = Load32(base, node + kStructScriptData);
  if (Load32(base, frame + kFrameCode) - 1 != data + w.site) return false;
  if (node == w.node.load(std::memory_order_relaxed)) return true;
  const uint8_t* code = base + data;
  for (uint32_t k = 0; k < w.size; ++k) {
    if (w.mask[k] && code[k] != w.bytes[k]) return false;
  }
  w.node.store(node, std::memory_order_relaxed);
  REXLOG_DEBUG("Aim shot: found {} script at {:08X}", w.name, data);
  return true;
}

// GNatives[246], FClamp: the aim's tick.
void Clamp(PPCContext& ctx, uint8_t* base) {
  if (AtSite(base, ctx.r4.u32, g_frame)) {
    if (!AimShotActive()) REXLOG_DEBUG("Aim shot: on");
    g_seen.store(Now(), std::memory_order_relaxed);
  }
  g_clamp(ctx, base);
}

// GNatives[171], float *: the sight's speed, quickened while the mouse moves
// it (its pushes are small: see AimShotMouse).
void Multiply(PPCContext& ctx, uint8_t* base) {
  const bool speed = Recent(g_mouse, 150) && AtSite(base, ctx.r4.u32, g_speed);
  const uint32_t result = ctx.r5.u32;
  g_multiply(ctx, base);
  if (speed) StoreFloat(base, result, LoadFloat(base, result) * kAimShotMouseSpeed);
}

PPCFunc* Wrap(rex::runtime::FunctionDispatcher* dispatcher, uint8_t* base, int native, PPCFunc* hook) {
  const uint32_t address = Load32(base, kGNatives + native * 4u);
  PPCFunc* original = dispatcher->GetFunction(address);
  if (!original) {
    REXLOG_WARN("Aim shot: GNatives[{}] ({:08X}) isn't recompiled code; not watched", native, address);
    return nullptr;
  }
  dispatcher->SetFunction(address, hook);
  return original;
}

}  // namespace

void StartAimShotWatch(rex::Runtime* runtime) {
  if (g_clamp || !runtime || !runtime->memory()) return;
  auto* dispatcher = runtime->function_dispatcher();
  if (!dispatcher) return;
  uint8_t* base = runtime->memory()->TranslateVirtual(0);
  g_clamp = Wrap(dispatcher, base, kAimFrameNative, Clamp);
  if (g_clamp) g_multiply = Wrap(dispatcher, base, kAimSpeedNative, Multiply);
}

bool AimShotActive() { return Recent(g_seen, 150); }

void AimShotMouse() { g_mouse.store(Now(), std::memory_order_relaxed); }

}  // namespace asura::game
