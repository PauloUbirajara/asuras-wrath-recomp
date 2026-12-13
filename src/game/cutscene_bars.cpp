#include "cutscene_bars.h"

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/types.h>

namespace asura::game {
namespace {

// UE3 globals and layouts in this build (as script_frame_scale.cpp).
constexpr uint32_t kGNatives = 0x8323ADE8;    // Native GNatives[]
constexpr int kNotEqualObject = 119;          // GNatives index: Object != Object
constexpr uint32_t kFrameNode = 16;           // FFrame: UStruct* Node
constexpr uint32_t kFrameCode = 24;           //         BYTE* Code
constexpr uint32_t kFrameLocals = 28;         //         BYTE* Locals
constexpr uint32_t kStructScriptData = 0x4C;  // UStruct: TArray<BYTE> Script
constexpr uint32_t kStructScriptNum = 0x50;

// BCGFxMovieText.CallPlayLetterBox(bool bIn), in-memory bytecode (object
// references 8 bytes) from BCGame.xxx via tools/ue3_script.py; pointers and
// names zeroed, `kMask` marks the bytes compared. Its != is at offset 4, and
// bIn (the only local) at Locals + 0.
constexpr uint8_t kBytes[] = {7,  0,  67, 130, 119, 1,  0,  0,  0,  0,  0,  0,  0,  0,
                              42, 22, 24, 0,   11,  27, 0,  0,  0,  0,  0,  0,  0,  0,
                              22, 22, 25, 1,   0,   0,  0,  0,  0,  0,  0,  0,  0,  16,
                              0,  0,  0,  0,   0,   0,  0,  0,  0,  28, 0,  0,  0,  0,
                              0,  0,  0,  0,   31,  80, 108, 97, 121, 0, 22, 4,  11, 83};
constexpr uint8_t kMask[] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1,
                             1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0,
                             0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0,
                             0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
static_assert(sizeof(kBytes) == 70 && sizeof(kMask) == 70);
constexpr uint32_t kNotEqualOffset = 4;

std::atomic<bool> g_removed{false};
PPCFunc* g_original = nullptr;
// The function's UFunction and bytecode once seen (script stays loaded), and
// the last node checked that wasn't it.
std::atomic<uint32_t> g_node{0}, g_data{0}, g_other{0};

uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, 4);
  return rex::byte_swap(value);
}
void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = rex::byte_swap(value);
  std::memcpy(base + address, &value, 4);
}

// Whether `frame` runs CallPlayLetterBox, at its != (the op just read).
bool InCallPlayLetterBox(uint8_t* base, uint32_t frame) {
  const uint32_t node = Load32(base, frame + kFrameNode);
  if (!node || node == g_other.load(std::memory_order_relaxed)) return false;
  const uint32_t data = Load32(base, node + kStructScriptData);
  if (node != g_node.load(std::memory_order_relaxed) ||
      data != g_data.load(std::memory_order_relaxed)) {
    bool same = Load32(base, node + kStructScriptNum) == sizeof(kBytes) && data;
    for (size_t i = 0; i < sizeof(kBytes) && same; ++i) {
      same = !kMask[i] || base[data + i] == kBytes[i];
    }
    if (!same) {
      g_other.store(node, std::memory_order_relaxed);
      return false;
    }
    g_node.store(node, std::memory_order_relaxed);
    g_data.store(data, std::memory_order_relaxed);
    REXLOG_DEBUG("Cutscene bars: CallPlayLetterBox at {:08X}", data);
  }
  return Load32(base, frame + kFrameCode) - 1 == data + kNotEqualOffset;
}

// GNatives[119]: A != B, into the UBOOL at r5.
void NotEqualObject(PPCContext& ctx, uint8_t* base) {
  const uint32_t frame = ctx.r4.u32, result = ctx.r5.u32;
  const bool check = g_removed.load(std::memory_order_relaxed) && InCallPlayLetterBox(base, frame);
  g_original(ctx, base);
  // Slide in (bIn true): LetterBoxMC counts as None. Sliding out goes on.
  if (check && Load32(base, Load32(base, frame + kFrameLocals)) != 0) {
    Store32(base, result, 0);
    // Once per run (each cutscene would log a line); the setting itself is
    // logged at startup ("Cutscene bars: removed").
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
      REXLOG_INFO("Cutscene bars: kept off the screen (first cutscene; not logged again)");
    }
  }
}

}  // namespace

void SetCutsceneBarsRemoved(bool removed) {
  if (g_removed.exchange(removed) != removed) {
    REXLOG_INFO("Cutscene bars: {}", removed ? "removed" : "shown");
  }
}

bool CutsceneBarsRemoved() { return g_removed.load(std::memory_order_relaxed); }

void StartCutsceneBars(rex::Runtime* runtime) {
  if (g_original || !runtime || !runtime->memory()) return;
  auto* dispatcher = runtime->function_dispatcher();
  if (!dispatcher) return;
  uint8_t* base = runtime->memory()->TranslateVirtual(0);
  const uint32_t address = Load32(base, kGNatives + kNotEqualObject * 4u);
  PPCFunc* original = address ? dispatcher->GetFunction(address) : nullptr;
  if (!original) {
    REXLOG_WARN("Cutscene bars: GNatives[{}] ({:08X}) isn't recompiled code; bars stay",
                kNotEqualObject, address);
    return;
  }
  g_original = original;
  dispatcher->SetFunction(address, &NotEqualObject);
}

}  // namespace asura::game
