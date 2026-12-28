#include "camera.h"
#include "scaleform_layout.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <cstring>
#include <mutex>
#include <string>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/types.h>

namespace asura::game {
// The player's controller seen by the view setup (ShootingMode).
void NotePlayerController(uint8_t* base, uint32_t controller);

namespace {

constexpr double kGameAspect = 16.0 / 9.0;

std::atomic<float> g_scale_x{1.0f}, g_scale_y{1.0f};  // widescreen
std::atomic<float> g_fov{1.0f};                        // field of view (tangent factor)
std::atomic<float> g_shake{1.0f};

rex::runtime::FunctionDispatcher* g_dispatcher = nullptr;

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

// --- Projection ---------------------------------------------------------------

// Inside the view setup (it can't nest, but a counter is as cheap).
thread_local int t_in_view = 0;

// FMatrix at `matrix` (row-major floats): M[0][0] at +0, M[1][1] at +20.
void AdjustProjection(uint8_t* base, uint32_t matrix) {
  const float fov = g_fov.load(std::memory_order_relaxed);
  // Wider than 16:9: more to the sides (Hor+). Narrower: the sides cut, the
  // same height kept (Hor-), not more above and below (Vert+), where the
  // game draws nothing (no floor, holes in the sky, the near plane).
  const float wide = g_scale_x.load(std::memory_order_relaxed);
  const float tall = g_scale_y.load(std::memory_order_relaxed);
  const float sx = wide / tall / fov;
  const float sy = 1.0f / fov;
  if (sx != 1.0f) StoreFloat(base, matrix + 0, LoadFloat(base, matrix + 0) * sx);
  if (sy != 1.0f) StoreFloat(base, matrix + 20, LoadFloat(base, matrix + 20) * sy);
}

// --- Field of view as the game reads it --------------------------------------
//
// Outside the view setup, a few functions read the controller's FOVAngle
// (APlayerController +932, degrees, horizontal) themselves, e.g. to tell
// whether a target is on screen (the rail shooters' lock-on): they get the
// angle the picture really shows (the projection above), or a target in the
// extra width counts as off screen and is locked and dropped every frame.
constexpr uint32_t kFovAngle = 932;
std::atomic<uint32_t> g_controller{0};

float ShownFovAngle(float degrees) {
  const float fov = g_fov.load(std::memory_order_relaxed);
  const float wide = g_scale_x.load(std::memory_order_relaxed);
  const float tall = g_scale_y.load(std::memory_order_relaxed);
  const float x_scale = wide / tall / fov;  // AdjustProjection's M[0][0] factor
  if (x_scale == 1.0f || !(degrees > 0.0f && degrees < 179.0f)) return degrees;
  constexpr double kHalfRadians = 3.14159265358979323846 / 360.0;
  const double half = std::atan(std::tan(degrees * kHalfRadians) / x_scale);
  return float(std::min(half / kHalfRadians, 179.0));
}

// Runs `original` with the controller's FOVAngle widened to ShownFovAngle,
// then puts it back (unless the call set a new one).
template <typename F>
void WithWideFov(uint8_t* base, F&& original) {
  const uint32_t controller = g_controller.load(std::memory_order_relaxed);
  if (!controller) {
    original();
    return;
  }
  const float angle = LoadFloat(base, controller + kFovAngle);
  const float shown = ShownFovAngle(angle);
  if (shown == angle) {
    original();
    return;
  }
  StoreFloat(base, controller + kFovAngle, shown);
  original();
  if (LoadFloat(base, controller + kFovAngle) == shown) {
    StoreFloat(base, controller + kFovAngle, angle);
  }
}

}  // namespace
}  // namespace asura::game

#define ASURA_WIDE_FOV_READER(addr)                                                     \
  extern "C" void __imp__##addr(PPCContext& ctx, uint8_t* base);                       \
  extern "C" REX_FUNC(addr) {                                                          \
    asura::game::WithWideFov(base, [&] { __imp__##addr(ctx, base); });                 \
  }
// The functions reading FOVAngle besides the view setup (found by its loads).
ASURA_WIDE_FOV_READER(sub_8284C928)
ASURA_WIDE_FOV_READER(sub_82955910)
ASURA_WIDE_FOV_READER(sub_829A4B50)
ASURA_WIDE_FOV_READER(sub_829A8500)

// ULocalPlayer::CalcSceneView.
extern "C" void __imp__sub_825B36B0(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_825B36B0) {
  // The player's controller (LocalPlayer->Actor), for WithWideFov.
  asura::game::g_controller.store(asura::game::Load32(base, ctx.r3.u32 + 64),
                                  std::memory_order_relaxed);
  asura::game::NotePlayerController(base, asura::game::g_controller.load(std::memory_order_relaxed));
  ++asura::game::t_in_view;
  __imp__sub_825B36B0(ctx, base);
  --asura::game::t_in_view;
}

// FPerspectiveMatrix(HalfFOVX, HalfFOVY, MultFOVX, MultFOVY, MinZ) into r3.
extern "C" void __imp__sub_825B7730(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_825B7730) {
  const uint32_t matrix = ctx.r3.u32;
  __imp__sub_825B7730(ctx, base);
  if (asura::game::t_in_view) asura::game::AdjustProjection(base, matrix);
}

// FPerspectiveMatrix(HalfFOV, Width, Height, MinZ) into r3 (aspect-constrained
// cameras: Width = the camera's AspectRatio, Height = 1).
extern "C" void __imp__sub_825B7830(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_825B7830) {
  const uint32_t matrix = ctx.r3.u32;
  __imp__sub_825B7830(ctx, base);
  if (asura::game::t_in_view) asura::game::AdjustProjection(base, matrix);
}

namespace asura::game {
namespace {

// --- Engine camera shake --------------------------------------------------------

constexpr uint32_t kUpdateCameraShakeSlot = 308;  // vtable byte offset
std::mutex g_shake_mutex;
uint32_t g_shake_target = 0;
PPCFunc* g_shake_original = nullptr;

// UCameraModifier_CameraShake::UpdateCameraShake(FLOAT DeltaTime,
// FCameraShakeInstance& Shake, TPOV& OutPOV): r6 = TPOV {FVector Location;
// FRotator Rotation; FLOAT FOV} (28 bytes), changed in place.
void UpdateCameraShakeHook(PPCContext& ctx, uint8_t* base) {
  const float shake = g_shake.load(std::memory_order_relaxed);
  const uint32_t pov = ctx.r6.u32;
  if (shake == 1.0f || !pov) {
    g_shake_original(ctx, base);
    return;
  }
  uint8_t before[28];
  std::memcpy(before, base + pov, sizeof(before));
  g_shake_original(ctx, base);
  for (uint32_t i = 0; i < 7; ++i) {
    const uint32_t at = pov + i * 4;
    uint32_t old_bits;
    std::memcpy(&old_bits, before + i * 4, 4);
    old_bits = rex::byte_swap(old_bits);
    if (i >= 3 && i < 6) {  // FRotator: ints (65536 = a turn); wraps like the game's
      const int32_t from = int32_t(old_bits), to = int32_t(Load32(base, at));
      const int32_t delta = int32_t(uint32_t(to) - uint32_t(from));
      Store32(base, at, uint32_t(from + int32_t(float(delta) * shake)));
    } else {
      float from;
      std::memcpy(&from, &old_bits, 4);
      StoreFloat(base, at, from + (LoadFloat(base, at) - from) * shake);
    }
  }
}

}  // namespace
}  // namespace asura::game

// execUpdateCameraShake: reads the script's parameters, then calls the
// virtual above. Hooked here only to find that virtual (the first time).
extern "C" void __imp__sub_824A5530(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_824A5530) {
  using namespace asura::game;
  if (g_dispatcher && ctx.r3.u32) {
    const uint32_t target = Load32(base, Load32(base, ctx.r3.u32) + kUpdateCameraShakeSlot);
    std::lock_guard lock(g_shake_mutex);
    if (target && !g_shake_target) {
      if (PPCFunc* original = g_dispatcher->GetFunction(target)) {
        g_shake_target = target;
        g_shake_original = original;
        g_dispatcher->SetFunction(target, &UpdateCameraShakeHook);
        REXLOG_INFO("Camera shake: hooked UpdateCameraShake at {:08X}", target);
      }
    } else if (target && target != g_shake_target) {
      static bool logged = false;
      if (!logged) REXLOG_WARN("Camera shake: another UpdateCameraShake at {:08X} (not scaled)", target);
      logged = true;
    }
  }
  __imp__sub_824A5530(ctx, base);
}

namespace asura::game {
namespace {

// --- Game camera shake (script) ---------------------------------------------------

constexpr uint32_t kGNatives = 0x8323ADE8;
constexpr int kSubtractFloat = 175;
constexpr uint32_t kFrameNode = 16, kFrameCode = 24;
constexpr uint32_t kStructScriptData = 0x4C, kStructScriptNum = 0x50;

// BCCameraModifierShake.CalcShake (1040 bytes in memory); its first bytes
// (ue3_script.py; object references zeroed) and the `1.0 - fShakePow` op.
constexpr uint32_t kCalcShakeSize = 1040;
constexpr uint8_t kCalcShakeStart[] = {20, 45};  // bAns = false: EX_LetBool, EX_BoolVariable
constexpr uint32_t kAddEqualOffset = 0x0C;          // ShakeTime += DeltaTime (GNatives 184)
constexpr uint32_t kSubtractOffset = 0xE0;

PPCFunc* g_subtract_original = nullptr;
std::atomic<uint32_t> g_calc_node{0}, g_calc_data{0}, g_other_node{0};

bool IsCalcShakeSite(uint8_t* base, uint32_t frame) {
  const uint32_t node = Load32(base, frame + kFrameNode);
  if (!node || node == g_other_node.load(std::memory_order_relaxed)) return false;
  const uint32_t data = Load32(base, node + kStructScriptData);
  if (node != g_calc_node.load(std::memory_order_relaxed) ||
      data != g_calc_data.load(std::memory_order_relaxed)) {
    // Size, the first two tokens, the += at 0x0C and the - at 0xE0.
    const bool same = data && Load32(base, node + kStructScriptNum) == kCalcShakeSize &&
                      base[data] == kCalcShakeStart[0] && base[data + 1] == kCalcShakeStart[1] &&
                      base[data + kAddEqualOffset] == 184 &&
                      base[data + kSubtractOffset] == kSubtractFloat;
    if (!same) {
      g_other_node.store(node, std::memory_order_relaxed);
      return false;
    }
    g_calc_node.store(node, std::memory_order_relaxed);
    g_calc_data.store(data, std::memory_order_relaxed);
  }
  return Load32(base, frame + kFrameCode) - 1 == data + kSubtractOffset;
}

// GNatives[175]: A - B (floats) into r5.
void SubtractFloat(PPCContext& ctx, uint8_t* base) {
  const float shake = g_shake.load(std::memory_order_relaxed);
  const uint32_t frame = ctx.r4.u32, result = ctx.r5.u32;
  const bool site = shake != 1.0f && IsCalcShakeSite(base, frame);
  g_subtract_original(ctx, base);
  if (site) StoreFloat(base, result, LoadFloat(base, result) * shake);
}

// --- Lock-on range (script) ------------------------------------------------------
//
// BCPlayerController_HeavyShoot.CheckRemoveLockOnTarget (the rail shooters)
// drops a lock-on once the target is further from the camera's axis than
//   Acos(Dot(CLine, CTLine)) > ((CameraCache.POV.FOV + 5) / 2) * DegToRad
// (the screen's half width at 16:9, plus 2.5 degrees). With more on the
// sides (Hor+), a target there was dropped and locked again every frame (the
// marker blinking, the lock-on sound repeating): that `>` (GNatives 177) gets
// the angle to the window's corner instead, plus the same 2.5 degrees, when
// that is more.
constexpr int kGreaterFloat = 177;
constexpr uint32_t kRemoveLockSize = 875;
constexpr uint32_t kRemoveLockGreater = 0x2E3;  // after `if !(` (EX_JumpIfNot + offset) at 0x2E0
PPCFunc* g_greater_original = nullptr;
std::atomic<uint32_t> g_lock_node{0}, g_lock_data{0}, g_lock_other{0};

// CheckRemoveLockOnTarget's bytecode: its size, `if !(Target == None)` at
// the start and `if !(... > ...)` at 0x2E0.
bool IsRemoveLockScript(uint8_t* base, uint32_t data) {
  return data && base[data] == 0x07 && base[data + 3] == 114 &&
         base[data + kRemoveLockGreater - 3] == 0x07 && base[data + kRemoveLockGreater] == kGreaterFloat;
}

bool IsRemoveLockSite(uint8_t* base, uint32_t frame) {
  const uint32_t node = Load32(base, frame + kFrameNode);
  if (!node || node == g_lock_other.load(std::memory_order_relaxed)) return false;
  const uint32_t data = Load32(base, node + kStructScriptData);
  if (node != g_lock_node.load(std::memory_order_relaxed) ||
      data != g_lock_data.load(std::memory_order_relaxed)) {
    const bool same = Load32(base, node + kStructScriptNum) == kRemoveLockSize &&
                      IsRemoveLockScript(base, data);
    if (!same) {
      g_lock_other.store(node, std::memory_order_relaxed);
      return false;
    }
    g_lock_node.store(node, std::memory_order_relaxed);
    g_lock_data.store(data, std::memory_order_relaxed);
    REXLOG_INFO("Widescreen: lock-on range check found at {:08X}", data);
  }
  return Load32(base, frame + kFrameCode) - 1 == data + kRemoveLockGreater;
}

// --- Shooting mode -------------------------------------------------------------
//
// The rail shooters: the player's controller is a
// BCPlayerController_ShootingBase (Shooting, VehicleShooting: carried along
// a spline path, aiming and shooting). Told by its class (or a parent)
// having that class's ForwardOnSpline, once per class.
// UObject (0x3C bytes): +0x28 Outer, +0x2C Name, +0x34 Class, +0x38
// ObjectArchetype; UField +0x3C Next; UStruct +0x40 SuperField, +0x44
// Children, +0x48 PropertiesSize, +0x4C Script.
constexpr uint32_t kObjectClass = 0x34, kFieldNext = 0x3C, kStructSuper = 0x40,
                   kStructChildren = 0x44, kStructSize = 0x48;
std::atomic<uint32_t> g_controller_class{0};
// ShootingBase.ForwardOnSpline: 2586 bytes, `PresentDistance += ...` (+=,
// GNatives 184) first, `if !(...)` (EX_JumpIfNot) at 0x1F.
constexpr uint32_t kForwardOnSplineSize = 2586;
bool IsForwardOnSplineScript(uint8_t* base, uint32_t data) {
  return base[data] == 184 && base[data + 0x1F] == 0x07;
}
std::atomic<bool> g_shooting{false};

bool ShootingClass(uint8_t* base, uint32_t cls, std::string* chain) {
  bool found = false;
  for (int depth = 0; cls && depth < 24; ++depth, cls = Load32(base, cls + kStructSuper)) {
    if (!ScaleformReadable(cls, kStructScriptNum + 4)) break;
    int fields = 0, functions = 0;
    uint32_t field = Load32(base, cls + kStructChildren);
    for (; field && fields < 8192 && ScaleformReadable(field, kStructScriptNum + 4);
         field = Load32(base, field + kFieldNext), ++fields) {
      const uint32_t num = Load32(base, field + kStructScriptNum);
      const uint32_t data = Load32(base, field + kStructScriptData);
      if (!num || num > 0x100000 || !ScaleformReadable(data, num)) continue;
      ++functions;
      if (num == kForwardOnSplineSize && IsForwardOnSplineScript(base, data)) found = true;
    }
    if (chain) {
      *chain += fmt::format(" {:08X}({} B, {} fields, {} scripts)", cls, Load32(base, cls + kStructSize),
                            fields, functions);
    }
  }
  return found;
}

}  // namespace

void NotePlayerController(uint8_t* base, uint32_t controller) {
  const uint32_t cls = ScaleformReadable(controller, kObjectClass + 4) ? Load32(base, controller + kObjectClass) : 0;
  if (cls == g_controller_class.load(std::memory_order_relaxed)) return;
  g_controller_class.store(cls, std::memory_order_relaxed);
  std::string chain;
  const bool shooting = cls && ShootingClass(base, cls, &chain);
  g_shooting.store(shooting, std::memory_order_relaxed);
  REXLOG_DEBUG("Game state: player controller {:08X}, class{}; shooting mode {}", controller, chain,
               shooting ? "on" : "off");
}

bool ShootingMode() { return g_shooting.load(std::memory_order_relaxed); }

namespace {

// The half angle (radians) from the camera's axis to the window's corner, for
// a camera of horizontal FOV `degrees` (16:9) as the projection shows it.
double CornerHalfAngle(double degrees) {
  const double fov = g_fov.load(std::memory_order_relaxed);
  const double wide = g_scale_x.load(std::memory_order_relaxed);
  const double tall = g_scale_y.load(std::memory_order_relaxed);
  const double t = std::tan(degrees * 3.14159265358979323846 / 360.0);
  const double tx = t / (wide / tall / fov);  // AdjustProjection's M[0][0] factor
  const double ty = t / kGameAspect * fov;    // and M[1][1]'s
  return std::atan(std::sqrt(tx * tx + ty * ty));
}

// FFrame::Step: the next expression into result.
void StepScript(PPCContext& ctx, uint8_t* base, uint32_t frame, uint32_t result) {
  const uint32_t code = Load32(base, frame + kFrameCode);
  const uint8_t op = base[code];
  Store32(base, frame + kFrameCode, code + 1);
  ctx.r3.u64 = Load32(base, frame + 20);  // FFrame::Object
  ctx.r4.u64 = frame;
  ctx.r5.u64 = result;
  g_dispatcher->GetFunction(Load32(base, kGNatives + op * 4u))(ctx, base);
}

// GNatives[177]: A > B (floats) into r5 (a UBOOL).
void GreaterFloat(PPCContext& ctx, uint8_t* base) {
  const uint32_t frame = ctx.r4.u32, result = ctx.r5.u32;
  const bool wide = g_scale_x.load(std::memory_order_relaxed) != 1.0f ||
                    g_fov.load(std::memory_order_relaxed) != 1.0f;
  if (!wide || !IsRemoveLockSite(base, frame)) {
    g_greater_original(ctx, base);
    return;
  }
  const uint32_t sp = ctx.r1.u32;
  const uint32_t stack = sp - 128;
  Store32(base, stack, sp);  // back chain
  ctx.r1.u64 = stack;
  const uint32_t a_local = stack + 80, b_local = stack + 84;
  StepScript(ctx, base, frame, a_local);
  StepScript(ctx, base, frame, b_local);
  Store32(base, frame + kFrameCode, Load32(base, frame + kFrameCode) + 1);  // EX_EndFunctionParms
  constexpr double kDegToRad = 0.01745329238474369;
  const double limit = LoadFloat(base, b_local);
  const double fov_degrees = limit / kDegToRad * 2.0 - 5.0;  // (FOV + 5) / 2 * DegToRad
  const double corner = CornerHalfAngle(fov_degrees) + 2.5 * kDegToRad;
  const double shown = std::max(limit, corner);
  Store32(base, result, LoadFloat(base, a_local) > shown ? 1u : 0u);
  ctx.r1.u64 = sp;
}

}  // namespace

void SetWidescreenAspect(double aspect) {
  float sx = 1.0f, sy = 1.0f;
  if (aspect > 0.0) {
    if (aspect > kGameAspect) sx = float(kGameAspect / aspect);
    else sy = float(aspect / kGameAspect);
  }
  const float old_x = g_scale_x.exchange(sx), old_y = g_scale_y.exchange(sy);
  if (old_x != sx || old_y != sy) {
    REXLOG_INFO("Widescreen: projection scale x {:.4f} y {:.4f} (window aspect {:.4f})", sx, sy,
                aspect);
  }
}

void SetCameraFov(int percent) {
  const float fov = float(std::clamp(percent, 50, 200)) / 100.0f;
  if (g_fov.exchange(fov) != fov) REXLOG_INFO("Camera: field of view {}%", percent);
}

void SetCameraShake(int percent) {
  const float shake = float(std::clamp(percent, 0, 100)) / 100.0f;
  if (g_shake.exchange(shake) != shake) REXLOG_INFO("Camera: shake {}%", percent);
}

void StartCameraHooks(rex::Runtime* runtime) {
  if (g_dispatcher || !runtime || !runtime->memory()) return;
  auto* dispatcher = runtime->function_dispatcher();
  if (!dispatcher) return;
  uint8_t* base = runtime->memory()->TranslateVirtual(0);
  const uint32_t address = Load32(base, kGNatives + kSubtractFloat * 4u);
  if (PPCFunc* original = address ? dispatcher->GetFunction(address) : nullptr) {
    g_subtract_original = original;
    dispatcher->SetFunction(address, &SubtractFloat);
  } else {
    REXLOG_WARN("Camera shake: GNatives[{}] ({:08X}) isn't recompiled code", kSubtractFloat,
                address);
  }
  const uint32_t greater = Load32(base, kGNatives + kGreaterFloat * 4u);
  if (PPCFunc* original = greater ? dispatcher->GetFunction(greater) : nullptr) {
    g_greater_original = original;
    dispatcher->SetFunction(greater, &GreaterFloat);
  } else {
    REXLOG_WARN("Widescreen: GNatives[{}] ({:08X}) isn't recompiled code", kGreaterFloat, greater);
  }
  g_dispatcher = dispatcher;
}

}  // namespace asura::game
