// Reading and calling a Scaleform movie's ActionScript from the host, on the
// game thread (from the movie's Advance hook): the menus' own variables
// (cursor, state, item counts) and methods (AddCursor, AddPage, hitTest, ...).
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>

struct PPCContext;

namespace asura::game {

// An ActionScript value as the host sees it (numbers, booleans, strings).
struct GfxValue {
  enum Type { kUndefined = 0, kNull = 1, kBool = 2, kNumber = 3, kString = 4, kObject = 6, kArray = 7, kClip = 8 };
  int type = kUndefined;
  double number = 0.0;
  bool boolean = false;
  std::string text;  // a string's (up to 256 bytes)
  bool defined() const { return type != kUndefined && type != kNull; }
  // A number or a boolean as a number, else `fallback`.
  double Number(double fallback = 0.0) const {
    return type == kNumber ? number : type == kBool ? (boolean ? 1.0 : 0.0) : fallback;
  }
  bool Truthy() const { return type == kBool ? boolean : type == kNumber ? number != 0.0 : defined(); }
};

// An argument for Call: a number or a boolean.
struct GfxArg {
  int type;
  double number;
  GfxArg(double n) : type(GfxValue::kNumber), number(n) {}
  GfxArg(int n) : type(GfxValue::kNumber), number(n) {}
  GfxArg(bool b) : type(GfxValue::kBool), number(b ? 1.0 : 0.0) {}
};

class GfxScript {
 public:
  // `root`: a GFxMovieRoot.
  GfxScript(PPCContext& ctx, uint8_t* base, uint32_t root) : ctx_(ctx), base_(base), root_(root) {}

  // The variable at `path` ("_root.mcInst_Main.m_state"); undefined if none.
  GfxValue Get(const std::string& path);
  double Number(const std::string& path, double fallback = -1.0) { return Get(path).Number(fallback); }
  bool Truthy(const std::string& path) { return Get(path).Truthy(); }

  // Calls the method at `path` ("_root.mcInst_Main.mcInst_Bar.AddCursor");
  // false if it isn't there.
  bool Call(const std::string& path, std::initializer_list<GfxArg> args = {}, GfxValue* result = nullptr);

  // Sets the variable at `path` to a number or a string (as ActionScript's
  // assignment does); false if it can't be set.
  bool Set(const std::string& path, double number);
  bool Set(const std::string& path, const std::string& text);

  // Whether the clip at `path` is shown (it and its parents) and the stage
  // point (x, y) is on its shapes (`shape`) or in its bounds (hitTest).
  bool Hit(const std::string& path, float x, float y, bool shape = true);

 private:
  bool Value(uint32_t address, GfxValue* out);  // reads a GFxValue, releasing it
  bool SetValue(const std::string& path, int type, double number, const std::string& text);
  PPCContext& ctx_;
  uint8_t* base_;
  uint32_t root_;
};

}  // namespace asura::game
