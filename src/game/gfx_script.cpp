// The host's way into a movie's ActionScript (gfx_script.h).
//
// GFxMovieRoot (vtable 0x82028C10):
//   +64 SetVariable(root r3, const char* path r4, const GFxValue* value r5,
//       set type r6 (0: normal)) -> bool;
//   +68 GetVariable(root r3, GFxValue* out r4, const char* path r5) -> bool;
//   +92 Invoke(root r3, const char* path r4, GFxValue* result r5,
//              const GFxValue* args r6, UInt count r7) -> bool.
// GFxValue (16 bytes): its object interface +0, type +4 (0x40: managed, to be
// released), value +8 (a double, a bool's byte, or a pointer; a managed
// string's points to the text's pointer). A managed
// value is let go by sub_82A14CA0(interface r3, GFxValue* r4, value word r5).
// Everything passed sits on the guest stack below the caller's frame.
#include "gfx_script.h"

#include "scaleform_layout.h"

#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

namespace asura::game {
namespace {

constexpr uint32_t kSetVariable = 64, kGetVariable = 68, kInvoke = 92;
constexpr uint32_t kRelease = 0x82A14CA0;
constexpr uint32_t kManaged = 0x40;
constexpr uint32_t kScratch = 1024;  // bytes of guest stack for a call's data

uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}
void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, 4);
}
void StoreDouble(uint8_t* base, uint32_t address, double value) {
  uint64_t v;
  std::memcpy(&v, &value, 8);
  v = __builtin_bswap64(v);
  std::memcpy(base + address, &v, 8);
}
double LoadDouble(uint8_t* base, uint32_t address) {
  uint64_t v;
  std::memcpy(&v, base + address, 8);
  v = __builtin_bswap64(v);
  double d;
  std::memcpy(&d, &v, 8);
  return d;
}

PPCFunc* Slot(uint8_t* base, uint32_t root, uint32_t offset) {
  if (!ScaleformReadable(root, 4)) return nullptr;
  const uint32_t vtable = Load32(base, root);
  if (!ScaleformReadable(vtable + offset, 4)) return nullptr;
  return rex::runtime::ResolveIndirectFunction(Load32(base, vtable + offset));
}

}  // namespace

bool GfxScript::Value(uint32_t address, GfxValue* out) {
  const uint32_t type = Load32(base_, address + 4);
  GfxValue v;
  v.type = int(type & ~kManaged);
  if (v.type == GfxValue::kNumber) v.number = LoadDouble(base_, address + 8);
  if (v.type == GfxValue::kBool) v.boolean = base_[address + 8] != 0;
  if (v.type == GfxValue::kString) {
    // Managed: a pointer to the text's pointer.
    uint32_t text = Load32(base_, address + 8);
    if ((type & kManaged) && ScaleformReadable(text, 4)) text = Load32(base_, text);
    for (uint32_t i = 0; i < 256 && ScaleformReadable(text + i, 1) && base_[text + i]; ++i) {
      v.text += char(base_[text + i]);
    }
  }
  if (type & kManaged) {
    if (PPCFunc* release = rex::runtime::ResolveIndirectFunction(kRelease)) {
      const PPCContext saved = ctx_;
      ctx_.r1.u64 = (address & ~15u) - 512;
      ctx_.r3.u64 = Load32(base_, address);
      ctx_.r4.u64 = address;
      ctx_.r5.u64 = Load32(base_, address + 8);
      release(ctx_, base_);
      ctx_ = saved;
    }
  }
  if (out) *out = v;
  return true;
}

GfxValue GfxScript::Get(const std::string& path) {
  GfxValue v;
  PPCFunc* get = Slot(base_, root_, kGetVariable);
  if (!get || path.size() > kScratch - 64) return v;
  const PPCContext saved = ctx_;
  const uint32_t data = (ctx_.r1.u32 - kScratch) & ~15u;
  const uint32_t out = data, text = data + 16;
  std::memset(base_ + out, 0, 16);
  std::memcpy(base_ + text, path.c_str(), path.size() + 1);
  ctx_.r1.u64 = data - 512;
  ctx_.r3.u64 = root_;
  ctx_.r4.u64 = out;
  ctx_.r5.u64 = text;
  get(ctx_, base_);
  const bool found = (ctx_.r3.u32 & 0xFF) != 0;
  ctx_ = saved;
  // (Below the caller's frame again: the release call gets its own room.)
  const PPCContext outer = ctx_;
  ctx_.r1.u64 = data;
  Value(out, found ? &v : nullptr);
  ctx_ = outer;
  return v;
}

bool GfxScript::Call(const std::string& path, std::initializer_list<GfxArg> args, GfxValue* result) {
  PPCFunc* invoke = Slot(base_, root_, kInvoke);
  if (!invoke || args.size() > 8 || path.size() > kScratch - 16 * 10) return false;
  const PPCContext saved = ctx_;
  const uint32_t data = (ctx_.r1.u32 - kScratch) & ~15u;
  const uint32_t out = data, list = data + 16, text = list + 16 * uint32_t(args.size());
  std::memset(base_ + data, 0, 16 * (1 + args.size()));
  uint32_t at = list;
  for (const GfxArg& a : args) {
    Store32(base_, at + 4, uint32_t(a.type));
    if (a.type == GfxValue::kBool) {
      base_[at + 8] = a.number != 0.0;
    } else {
      StoreDouble(base_, at + 8, a.number);
    }
    at += 16;
  }
  std::memcpy(base_ + text, path.c_str(), path.size() + 1);
  ctx_.r1.u64 = data - 512;
  ctx_.r3.u64 = root_;
  ctx_.r4.u64 = text;
  ctx_.r5.u64 = out;
  ctx_.r6.u64 = args.size() ? list : 0;
  ctx_.r7.u64 = args.size();
  invoke(ctx_, base_);
  const bool done = (ctx_.r3.u32 & 0xFF) != 0;
  ctx_ = saved;
  const PPCContext outer = ctx_;
  ctx_.r1.u64 = data;
  GfxValue v;
  Value(out, &v);
  ctx_ = outer;
  if (result) *result = done ? v : GfxValue{};
  return done;
}

bool GfxScript::SetValue(const std::string& path, int type, double number, const std::string& text) {
  PPCFunc* set = Slot(base_, root_, kSetVariable);
  if (!set || path.size() + text.size() > kScratch - 64) return false;
  const PPCContext saved = ctx_;
  const uint32_t data = (ctx_.r1.u32 - kScratch) & ~15u;
  // The value (unmanaged: a string's text is the movie's to copy), its
  // text, the path.
  const uint32_t value = data, chars = data + 16, name = chars + uint32_t(text.size()) + 1;
  std::memset(base_ + value, 0, 16);
  Store32(base_, value + 4, uint32_t(type));
  if (type == GfxValue::kString) {
    std::memcpy(base_ + chars, text.c_str(), text.size() + 1);
    Store32(base_, value + 8, chars);
  } else {
    StoreDouble(base_, value + 8, number);
  }
  std::memcpy(base_ + name, path.c_str(), path.size() + 1);
  ctx_.r1.u64 = data - 512;
  ctx_.r3.u64 = root_;
  ctx_.r4.u64 = name;
  ctx_.r5.u64 = value;
  ctx_.r6.u64 = 0;
  set(ctx_, base_);
  const bool done = (ctx_.r3.u32 & 0xFF) != 0;
  ctx_ = saved;
  return done;
}
bool GfxScript::Set(const std::string& path, double number) {
  return SetValue(path, GfxValue::kNumber, number, {});
}
bool GfxScript::Set(const std::string& path, const std::string& text) {
  return SetValue(path, GfxValue::kString, 0.0, text);
}

bool GfxScript::Hit(const std::string& path, float x, float y, bool shape) {
  // Shown: each clip from _root down.
  for (size_t dot = path.find('.'); dot != std::string::npos; dot = path.find('.', dot + 1)) {
    const GfxValue shown = Get(path.substr(0, path.find('.', dot + 1)) + "._visible");
    if (shown.type == GfxValue::kBool && !shown.boolean) return false;
  }
  GfxValue hit;
  return Call(path + ".hitTest", {double(x), double(y), shape}, &hit) && hit.Truthy();
}

}  // namespace asura::game
