#include "script_frame_scale.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/types.h>

namespace asura::game {
namespace {

struct ScriptFunction {
  const char* name;
  uint32_t size;          // in-memory bytecode size (pointers are 8 bytes)
  const uint8_t* bytes;   // pointers and names zeroed
  const uint8_t* mask;    // 1 = compare this byte
};

struct ScriptSite {
  int function;     // index into kScriptFunctions
  uint32_t offset;  // the native op's offset in the function's bytecode
  int native;       // GNatives index
};

#include "script_frame_sites.inc"

// UE3 globals and layouts in this build (default.xex).
constexpr uint32_t kGNatives = 0x8323ADE8;    // Native GNatives[] (PPC function addresses)
constexpr uint32_t kGProperty = 0x83284AA0;   // UProperty* GProperty
constexpr uint32_t kGPropAddr = 0x83284AB8;   // BYTE* GPropAddr
constexpr uint32_t kGPropObject = 0x83284ABC; // UObject* GPropObject
constexpr uint32_t kFrameNode = 16;           // FFrame: UStruct* Node
constexpr uint32_t kFrameObject = 20;         //         UObject* Object
constexpr uint32_t kFrameCode = 24;           //         BYTE* Code
constexpr uint32_t kStructScriptData = 0x4C;  // UStruct: TArray<BYTE> Script
constexpr uint32_t kStructScriptNum = 0x50;
constexpr uint32_t kPropertyChangedSlot = 192;  // the vfunc op= natives call on GPropObject

// GNatives indices of the wrapped operators, with the addresses they had.
constexpr int kAddEqualInt = 161, kSubtractEqualInt = 162;
constexpr int kAddEqualFloat = 184, kSubtractEqualFloat = 185;
constexpr int kMultiplyVectorFloat = 212;
struct NativeSlot {
  int index;
  uint32_t address;
};
constexpr NativeSlot kNatives[] = {{kAddEqualInt, 0x82251DB0},
                                   {kSubtractEqualInt, 0x82251E98},
                                   {kAddEqualFloat, 0x82253288},
                                   {kSubtractEqualFloat, 0x82253388},
                                   {kMultiplyVectorFloat, 0x82255648}};

// BCAIController's rotation natives (exec, then the C++ virtual they call with
// the rate in f1).
struct RotationNative {
  uint32_t exec;
  uint32_t vtable_offset;
};
constexpr RotationNative kRotationNatives[] = {
    {0x8293C618, 1128},  // InterpRotationY(Actor, Rate)
    {0x8293C6D0, 1132},  // InterpRotationYtoActor(Rate, Actor)
    {0x8293C788, 1136},  // InterpRotationYtoLocation(Rate, Location)
};
constexpr int kRotationNativeCount = sizeof(kRotationNatives) / sizeof(kRotationNatives[0]);

rex::runtime::FunctionDispatcher* g_dispatcher = nullptr;
PPCFunc* g_original[256] = {};
std::atomic<float> g_scale{1.0f};

uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, 4);
  return rex::byte_swap(value);
}
void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = rex::byte_swap(value);
  std::memcpy(base + address, &value, 4);
}
float LoadFloat(uint8_t* base, uint32_t address) {
  const uint32_t bits = Load32(base, address);
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}
void StoreFloat(uint8_t* base, uint32_t address, float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  Store32(base, address, bits);
}

void CallGuest(PPCContext& ctx, uint8_t* base, uint32_t address) {
  g_dispatcher->GetFunction(address)(ctx, base);
}

// FFrame::Step: runs the next expression of the script into result.
void Step(PPCContext& ctx, uint8_t* base, uint32_t frame, uint32_t result) {
  const uint32_t code = Load32(base, frame + kFrameCode);
  const uint8_t op = base[code];
  Store32(base, frame + kFrameCode, code + 1);
  ctx.r3.u64 = Load32(base, frame + kFrameObject);
  ctx.r4.u64 = frame;
  ctx.r5.u64 = result;
  CallGuest(ctx, base, Load32(base, kGNatives + op * 4u));
}

// --- Sites ------------------------------------------------------------------

// The script function (UFunction / UState) a frame runs, by its bytecode:
// index into kScriptFunctions, or -1. Script stays loaded, so it's cached by
// the node's address (with its bytecode's, in case the node is reused).
struct NodeInfo {
  uint32_t data;
  int function;
};
std::mutex g_nodes_mutex;
std::unordered_map<uint32_t, NodeInfo> g_nodes;

int MatchFunction(uint8_t* base, uint32_t data, uint32_t size) {
  for (int i = 0; i < int(std::size(kScriptFunctions)); ++i) {
    const ScriptFunction& f = kScriptFunctions[i];
    if (f.size != size) continue;
    const uint8_t* code = base + data;
    bool same = true;
    for (uint32_t k = 0; k < size && same; ++k) same = !f.mask[k] || code[k] == f.bytes[k];
    if (same) return i;
  }
  return -1;
}

// The site the op just read (native, at Code - 1) belongs to, or nullptr.
const ScriptSite* FindSite(uint8_t* base, uint32_t frame, int native) {
  const uint32_t node = Load32(base, frame + kFrameNode);
  const uint32_t op = Load32(base, frame + kFrameCode) - 1;
  if (!node) return nullptr;
  const uint32_t data = Load32(base, node + kStructScriptData);
  const uint32_t size = Load32(base, node + kStructScriptNum);
  if (op < data || op - data >= size) return nullptr;  // not script bytecode (a native's own Step)
  int function;
  {
    std::lock_guard lock(g_nodes_mutex);
    auto it = g_nodes.find(node);
    if (it == g_nodes.end() || it->second.data != data) {
      function = MatchFunction(base, data, size);
      g_nodes[node] = {data, function};
      if (function >= 0) {
        REXLOG_DEBUG("Script frame scaling: found {} at {:08X}", kScriptFunctions[function].name,
                     data);
      }
    } else {
      function = it->second.function;
    }
  }
  if (function < 0) return nullptr;
  const uint32_t offset = op - data;
  for (const ScriptSite& site : kScriptSites) {
    if (site.function == function && site.offset == offset && site.native == native) return &site;
  }
  return nullptr;
}

float Scale() { return g_scale.load(std::memory_order_relaxed); }

// --- Census (debugging: which script functions do per-tick maths) ------------
//
// ASURA_SCRIPT_CENSUS=<folder>: touching <folder>/census.now records, for 3
// seconds, every script function that calls a float / vector operator, then
// writes census_N.txt (bytecode address, size, calls) and each function's
// bytecode (fn_<address>.bin) there, to match with tools/ue3_script.py.
std::string g_census_dir;
std::mutex g_census_mutex;
bool g_census_on = false;
std::chrono::steady_clock::time_point g_census_until;
std::unordered_map<uint32_t, std::pair<uint32_t, uint64_t>> g_census;  // data -> size, calls
int g_census_count = 0;
PPCFunc* g_census_original[256] = {};

void CensusPoll(uint8_t* base) {
  static auto next_poll = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(g_census_mutex);
  if (g_census_on && now >= g_census_until) {
    g_census_on = false;
    const std::string list = g_census_dir + "/census_" + std::to_string(++g_census_count) + ".txt";
    if (FILE* f = std::fopen(list.c_str(), "w")) {
      for (const auto& [data, entry] : g_census) {
        std::fprintf(f, "%08X %u %llu\n", data, entry.first, (unsigned long long)entry.second);
        char name[64];
        std::snprintf(name, sizeof(name), "/fn_%08X.bin", data);
        if (FILE* b = std::fopen((g_census_dir + name).c_str(), "wb")) {
          std::fwrite(base + data, 1, entry.first, b);
          std::fclose(b);
        }
      }
      std::fclose(f);
    }
    REXLOG_INFO("Script census: {} functions -> {}", g_census.size(), list);
    g_census.clear();
  }
  if (now < next_poll) return;
  next_poll = now + std::chrono::milliseconds(250);
  const std::string trigger = g_census_dir + "/census.now";
  std::error_code ec;
  if (!g_census_on && std::filesystem::exists(trigger, ec)) {
    std::filesystem::remove(trigger, ec);
    g_census_on = true;
    g_census_until = now + std::chrono::seconds(3);
    REXLOG_INFO("Script census: recording 3 s");
  }
}

void CensusRecord(uint8_t* base, uint32_t frame) {
  if (g_census_dir.empty()) return;
  CensusPoll(base);
  if (!g_census_on) return;
  const uint32_t node = Load32(base, frame + kFrameNode);
  if (!node) return;
  const uint32_t data = Load32(base, node + kStructScriptData);
  const uint32_t size = Load32(base, node + kStructScriptNum);
  const uint32_t op = Load32(base, frame + kFrameCode) - 1;
  if (op < data || op - data >= size) return;
  std::lock_guard lock(g_census_mutex);
  auto& entry = g_census[data];
  entry.first = size;
  ++entry.second;
}

template <int kNative>
void CensusOnly(PPCContext& ctx, uint8_t* base) {
  CensusRecord(base, ctx.r4.u32);
  g_census_original[kNative](ctx, base);
}
// Operators recorded only (not scaled): float * + -, vector + -, vector * float the other way.
constexpr int kCensusNatives[] = {171, 174, 175, 213, 215, 216, 223, 224};
template <int... I>
constexpr std::array<PPCFunc*, sizeof...(I)> MakeCensus(std::integer_sequence<int, I...>) {
  return {&CensusOnly<kCensusNatives[I]>...};
}
constexpr auto kCensusWrappers = MakeCensus(std::make_integer_sequence<int, int(std::size(kCensusNatives))>{});

// --- Wrapped operators --------------------------------------------------------

// A op= B as the original natives do it (UObject::execAddEqual_FloatFloat and
// co.), with B scaled. Fractions of an int step carry over to the next frame.
std::unordered_map<const ScriptSite*, double> g_int_carry;

template <int kNative>
void OpAssign(PPCContext& ctx, uint8_t* base) {
  const uint32_t frame = ctx.r4.u32;
  CensusRecord(base, frame);
  const uint32_t result = ctx.r5.u32;
  const float scale = Scale();
  const ScriptSite* site = scale != 1.0f ? FindSite(base, frame, kNative) : nullptr;
  if (!site) {
    g_original[kNative](ctx, base);
    return;
  }
  const uint32_t sp = ctx.r1.u32;
  const uint32_t stack = sp - 128;
  Store32(base, stack, sp);  // back chain
  ctx.r1.u64 = stack;
  const uint32_t a_local = stack + 80, b_local = stack + 84;
  Store32(base, kGPropAddr, 0);
  Store32(base, a_local, 0);
  Step(ctx, base, frame, a_local);
  if (const uint32_t object = Load32(base, kGPropObject)) {
    ctx.r3.u64 = object;
    ctx.r4.u64 = Load32(base, kGProperty);
    CallGuest(ctx, base, Load32(base, Load32(base, object) + kPropertyChangedSlot));
  }
  uint32_t a = Load32(base, kGPropAddr);
  if (!a) a = a_local;
  Store32(base, b_local, 0);
  Step(ctx, base, frame, b_local);
  Store32(base, frame + kFrameCode, Load32(base, frame + kFrameCode) + 1);  // EX_EndFunctionParms
  if constexpr (kNative == kAddEqualFloat || kNative == kSubtractEqualFloat) {
    const float b = LoadFloat(base, b_local) * scale;
    const float value = kNative == kAddEqualFloat ? LoadFloat(base, a) + b : LoadFloat(base, a) - b;
    StoreFloat(base, a, value);
    StoreFloat(base, result, value);
  } else {
    double& carry = g_int_carry[site];
    const double step = double(int32_t(Load32(base, b_local))) * scale + carry;
    const int32_t b = int32_t(std::lround(step));
    carry = step - b;
    const int32_t current = int32_t(Load32(base, a));
    const int32_t value = kNative == kAddEqualInt ? current + b : current - b;
    Store32(base, a, uint32_t(value));
    Store32(base, result, uint32_t(value));
  }
  ctx.r1.u64 = sp;
}

// Vector * float: the product scaled (a per-tick step or blend).
void MultiplyVectorFloat(PPCContext& ctx, uint8_t* base) {
  CensusRecord(base, ctx.r4.u32);
  const uint32_t result = ctx.r5.u32;
  const float scale = Scale();
  const ScriptSite* site = scale != 1.0f ? FindSite(base, ctx.r4.u32, kMultiplyVectorFloat) : nullptr;
  g_original[kMultiplyVectorFloat](ctx, base);
  if (!site) return;
  for (uint32_t i = 0; i < 3; ++i) StoreFloat(base, result + i * 4, LoadFloat(base, result + i * 4) * scale);
}

// --- Rotation natives ---------------------------------------------------------

// A per-tick blend towards the target by Rate: over a shorter frame the same
// blend per second is 1 - (1 - Rate)^scale.
double ScaleRate(double rate, float scale) {
  if (rate <= 0.0 || rate >= 1.0) return rate;
  return 1.0 - std::pow(1.0 - rate, double(scale));
}

PPCFunc* g_rotation_exec[kRotationNativeCount] = {};
thread_local bool t_script_rotation = false;

// The C++ virtuals (one per implementation the vtables point at).
constexpr int kRotationTargetPool = 8;
std::mutex g_targets_mutex;
std::unordered_map<uint32_t, int> g_target_slot;
PPCFunc* g_target_original[kRotationTargetPool] = {};
int g_target_count = 0;

template <int N>
void RotationTarget(PPCContext& ctx, uint8_t* base) {
  if (t_script_rotation) {
    t_script_rotation = false;
    const float scale = Scale();
    if (scale != 1.0f) ctx.f1.f64 = ScaleRate(ctx.f1.f64, scale);
  }
  g_target_original[N](ctx, base);
}

template <int... N>
constexpr std::array<PPCFunc*, sizeof...(N)> MakeTargets(std::integer_sequence<int, N...>) {
  return {&RotationTarget<N>...};
}
constexpr auto kRotationTargets = MakeTargets(std::make_integer_sequence<int, kRotationTargetPool>{});

bool HookTarget(uint32_t target) {
  std::lock_guard lock(g_targets_mutex);
  if (g_target_slot.count(target)) return true;
  if (g_target_count == kRotationTargetPool) return false;
  PPCFunc* original = g_dispatcher->GetFunction(target);
  if (!original) return false;
  const int slot = g_target_count++;
  g_target_original[slot] = original;
  g_dispatcher->SetFunction(target, kRotationTargets[slot]);
  g_target_slot[target] = slot;
  REXLOG_DEBUG("Script frame scaling: rotation target {:08X}", target);
  return true;
}

template <int K>
void RotationExec(PPCContext& ctx, uint8_t* base) {
  const uint32_t self = ctx.r3.u32;
  const uint32_t vtable = self ? Load32(base, self) : 0;
  const uint32_t target = vtable ? Load32(base, vtable + kRotationNatives[K].vtable_offset) : 0;
  t_script_rotation = target && Scale() != 1.0f && HookTarget(target);
  g_rotation_exec[K](ctx, base);
  t_script_rotation = false;
}

template <int... K>
constexpr std::array<PPCFunc*, sizeof...(K)> MakeExecs(std::integer_sequence<int, K...>) {
  return {&RotationExec<K>...};
}
constexpr auto kRotationExecs = MakeExecs(std::make_integer_sequence<int, kRotationNativeCount>{});

PPCFunc* OperatorWrapper(int index) {
  switch (index) {
    case kAddEqualInt: return &OpAssign<kAddEqualInt>;
    case kSubtractEqualInt: return &OpAssign<kSubtractEqualInt>;
    case kAddEqualFloat: return &OpAssign<kAddEqualFloat>;
    case kSubtractEqualFloat: return &OpAssign<kSubtractEqualFloat>;
    case kMultiplyVectorFloat: return &MultiplyVectorFloat;
  }
  return nullptr;
}

}  // namespace

void SetScriptFrameTime(double seconds, bool active) {
  float scale = 1.0f;
  if (active && seconds > 0.0) scale = float(std::min(seconds * 30.0, 1.0));
  g_scale.store(scale, std::memory_order_relaxed);
  static double since_log = 0.0;
  since_log += seconds;
  if (since_log >= 5.0) {
    since_log = 0.0;
    REXLOG_DEBUG("Script frame scaling: frame {:.1f} ms, scale {:.3f}", seconds * 1000.0, scale);
  }
}

void StartScriptFrameScale(rex::Runtime* runtime) {
  if (g_dispatcher || !runtime || !runtime->memory()) return;
  auto* dispatcher = runtime->function_dispatcher();
  if (!dispatcher) return;
  uint8_t* base = runtime->memory()->TranslateVirtual(0);
  // Only on the build these addresses are for: GNatives must hold the operators.
  for (const NativeSlot& slot : kNatives) {
    if (Load32(base, kGNatives + slot.index * 4u) != slot.address) {
      REXLOG_WARN("Script frame scaling: GNatives[{}] isn't {:08X}; not installed", slot.index,
                  slot.address);
      return;
    }
  }
  g_dispatcher = dispatcher;
  for (const NativeSlot& slot : kNatives) {
    g_original[slot.index] = dispatcher->GetFunction(slot.address);
    if (!g_original[slot.index]) {
      REXLOG_WARN("Script frame scaling: native {:08X} isn't recompiled code", slot.address);
      continue;
    }
    dispatcher->SetFunction(slot.address, OperatorWrapper(slot.index));
  }
  for (int k = 0; k < kRotationNativeCount; ++k) {
    g_rotation_exec[k] = dispatcher->GetFunction(kRotationNatives[k].exec);
    if (g_rotation_exec[k]) dispatcher->SetFunction(kRotationNatives[k].exec, kRotationExecs[k]);
  }
  if (const char* census = std::getenv("ASURA_SCRIPT_CENSUS"); census && *census) {
    g_census_dir = census;
    for (size_t i = 0; i < std::size(kCensusNatives); ++i) {
      const uint32_t address = Load32(base, kGNatives + kCensusNatives[i] * 4u);
      g_census_original[kCensusNatives[i]] = dispatcher->GetFunction(address);
      if (g_census_original[kCensusNatives[i]]) dispatcher->SetFunction(address, kCensusWrappers[i]);
    }
    REXLOG_INFO("Script census: touch {}/census.now to record", g_census_dir);
  }
  REXLOG_INFO("Script frame scaling: {} script sites in {} functions", std::size(kScriptSites),
              std::size(kScriptFunctions));
}

}  // namespace asura::game
