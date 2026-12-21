#pragma once
// How the launcher names and draws a controller's controls: as on an Xbox
// controller, or as on a PlayStation one (Controls > Controller > Button
// prompts). One implementation per family; PadStyleFor picks it.
//   Names are English (T() translates the words; L1, Select... are printed
//   on the pad and stay as they are).
//   Art is a file name in assets/buttons/touch (the touch controls' Kenney
//   art, see its README), without ".png"; null when the family has none.

#include <string_view>

namespace asura::ui {

class PadStyle {
 public:
  virtual ~PadStyle() = default;
  virtual bool PlayStation() const = 0;
  // A control's name (pad_remap.h PadControl), short: the live view, rebinds.
  virtual const char* Short(int control) const = 0;
  // A name the launcher writes the Xbox way ("A", "Left shoulder"...) as
  // this family has it, or null to keep it.
  virtual const char* Rename(std::string_view xbox) const = 0;
  virtual const char* Guide() const = 0;
  // The button that goes back (held in the controller test).
  virtual const char* BackButton() const = 0;
  virtual const char* LeftTrigger() const = 0;
  virtual const char* RightTrigger() const = 0;

  // Art: a control's, the Guide button's, and the D-pad's (direction 0 up,
  // 1 down, 2 left, 3 right; -1 none pressed).
  virtual const char* Art(int control) const = 0;
  virtual const char* GuideArt() const = 0;
  virtual const char* TriggerArt(bool right) const = 0;
  virtual const char* DpadArt(int direction) const = 0;
};

class XboxPadStyle final : public PadStyle {
 public:
  bool PlayStation() const override { return false; }
  const char* Short(int control) const override;
  const char* Rename(std::string_view) const override { return nullptr; }
  const char* Guide() const override { return "Guide"; }
  const char* BackButton() const override { return "B"; }
  const char* LeftTrigger() const override { return "LT"; }
  const char* RightTrigger() const override { return "RT"; }
  const char* Art(int control) const override;
  const char* GuideArt() const override { return "guide"; }
  const char* TriggerArt(bool right) const override { return right ? "rt" : "lt"; }
  const char* DpadArt(int direction) const override;
};

class PlayStationPadStyle final : public PadStyle {
 public:
  bool PlayStation() const override { return true; }
  const char* Short(int control) const override;
  const char* Rename(std::string_view xbox) const override;
  const char* Guide() const override { return "PS"; }
  const char* BackButton() const override { return "Circle"; }
  const char* LeftTrigger() const override { return "L2"; }
  const char* RightTrigger() const override { return "R2"; }
  const char* Art(int control) const override;
  // Not in the art pack (the PS logo): a plain round button, "PS" drawn on it.
  const char* GuideArt() const override { return "ps_home"; }
  const char* TriggerArt(bool right) const override { return right ? "ps_r2" : "ps_l2"; }
  const char* DpadArt(int direction) const override;
};

const PadStyle& PadStyleFor(bool playstation);

}  // namespace asura::ui
