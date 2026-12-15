// Smooth baked Matinee move tracks above 30 fps.
//
// The cutscene cameras and actors (STE packages) are baked with a key every
// 1/30 s, mode CIM_CurveUser and every tangent zero. At 30 fps the game lands
// on the keys; above it the cubic between two keys eases to a stop at each key,
// so the camera judders at 30 Hz (speed 0.5x..1.4x within every 33 ms).
//
// On the first evaluation of such a track the tangents are filled in place
// with clamped Catmull-Rom ones (UE3's CIM_CurveAutoClamped rule: zero at a
// local extremum or hold). The curve still passes through every key, so the
// poses at the keys (all 30 fps ever saw) are unchanged. Shot cuts (one jump
// far bigger than its neighbours) snap at the key instead of flying across.
//
// Settings > Enhancements > Cutscenes (matinee_curves.h); ASURA_SMOOTH_MATINEE=0/1
// overrides it.

#include "matinee_curves.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/types.h>

namespace asura::game {
namespace {

// FInterpCurvePoint<FVector>: InVal, OutVal, ArriveTangent, LeaveTangent, InterpMode.
constexpr uint32_t kPointSize = 44;
constexpr uint32_t kOutVal = 4, kArrive = 16, kLeave = 28, kMode = 40;
constexpr uint8_t kConstant = 2, kCurveUser = 3;
// FInterpCurve::InterpMethod: IMT_UseBrokenTangentEval (tangents not scaled
// by the key interval).
constexpr uint8_t kBrokenTangentEval = 2;

uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}
float LoadF(uint8_t* base, uint32_t address) {
  const uint32_t v = Load32(base, address);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreF(uint8_t* base, uint32_t address, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(base + address, &v, 4);
}

std::atomic<bool> g_enabled{true};

bool Enabled() { return g_enabled.load(std::memory_order_relaxed); }

std::mutex g_mutex;
std::unordered_set<uint64_t> g_seen;
int g_fixed = 0;

// curve = guest address of an FInterpCurveVector (Points data, Num, Max, InterpMethod).
void SmoothCurve(uint8_t* base, uint32_t curve, bool euler) {
  const uint32_t points = Load32(base, curve);
  const uint32_t count = Load32(base, curve + 4);
  if (!points || count < 8 || count > 100000) return;
  {
    std::lock_guard lock(g_mutex);
    if (!g_seen.insert((uint64_t(points) << 32) | count).second) return;
  }
  // Only baked tracks: all CurveUser, all tangents zero, keys every 1/30 s.
  int regular = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t p = points + i * kPointSize;
    if (base[p + kMode] != kCurveUser) return;
    for (uint32_t o = kArrive; o < kMode; o += 4)
      if (LoadF(base, p + o) != 0.0f) return;
    if (i && std::fabs(LoadF(base, p) - LoadF(base, p - kPointSize) - 1.0f / 30) < 0.002f)
      ++regular;
  }
  if (regular < int(count - 1) * 9 / 10) return;

  const bool broken = base[curve + 12] == kBrokenTangentEval;
  auto time = [&](uint32_t i) { return LoadF(base, points + i * kPointSize); };
  auto value = [&](uint32_t i, int c) {
    return LoadF(base, points + i * kPointSize + kOutVal + c * 4);
  };
  // Shot cuts: one key-to-key jump far bigger than the steps beside it. The
  // key before a cut holds until the cut (CIM_Constant), as 30 fps shows it,
  // and neither side of a cut leans on the other for its tangent.
  std::vector<float> step(count + 1, 0.0f);
  for (uint32_t i = 1; i < count; ++i) {
    float d = 0;
    for (int c = 0; c < 3; ++c) {
      const float delta = value(i, c) - value(i - 1, c);
      d = euler ? std::max(d, std::fabs(delta)) : d + delta * delta;
    }
    step[i] = euler ? d : std::sqrt(d);
  }
  std::vector<bool> cut(count + 1, false);  // cut[i]: key i-1 -> i
  int cuts = 0;
  for (uint32_t i = 1; i < count; ++i) {
    const float beside = std::max(step[i - 1], step[i + 1]);
    if (step[i] > (euler ? 20.0f : 50.0f) && step[i] > 8.0f * beside) {
      cut[i] = true;
      ++cuts;
    }
  }
  std::vector<float> tangents(count * 3, 0.0f);
  for (uint32_t i = 1; i + 1 < count; ++i) {
    const uint32_t lo = cut[i] ? i : i - 1, hi = cut[i + 1] ? i : i + 1;
    if (lo == hi) continue;
    const float span = time(hi) - time(lo);
    if (span <= 0) continue;
    for (int c = 0; c < 3; ++c) {
      const float v0 = value(lo, c), v1 = value(i, c), v2 = value(hi, c);
      // Extremum or hold: flat, no overshoot.
      if (lo < i && i < hi && ((v1 >= v0 && v1 >= v2) || (v1 <= v0 && v1 <= v2))) continue;
      float tangent = (v2 - v0) / span;
      // The broken evaluation takes the tangent per key interval.
      if (broken) tangent *= span / float(hi - lo);
      tangents[i * 3 + c] = tangent;
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t p = points + i * kPointSize;
    for (int c = 0; c < 3; ++c) {
      StoreF(base, p + kArrive + c * 4, tangents[i * 3 + c]);
      StoreF(base, p + kLeave + c * 4, tangents[i * 3 + c]);
    }
    if (cut[i + 1]) base[p + kMode] = kConstant;
  }
  std::lock_guard lock(g_mutex);
  ++g_fixed;
  REXLOG_DEBUG("Matinee: smoothed a baked {} track ({} keys, {} cuts, {} tracks so far)",
               euler ? "rotation" : "position", count, cuts, g_fixed);
}

}  // namespace

void SetMatineeSmoothing(bool on) {
  if (const char* v = std::getenv("ASURA_SMOOTH_MATINEE"); v && v[0]) on = v[0] != '0';
  g_enabled.store(on, std::memory_order_relaxed);
}

}  // namespace asura::game

// UInterpTrackMove position / rotation evaluation (track in r4; PosTrack at
// +104, EulerTrack at +120, each Points, Num, Max, InterpMethod).
extern "C" void __imp__sub_824EB658(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_824EB658) {
  if (asura::game::Enabled()) asura::game::SmoothCurve(base, ctx.r4.u32 + 104, false);
  __imp__sub_824EB658(ctx, base);
}

extern "C" void __imp__sub_824EBB78(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_824EBB78) {
  if (asura::game::Enabled()) asura::game::SmoothCurve(base, ctx.r4.u32 + 120, true);
  __imp__sub_824EBB78(ctx, base);
}
