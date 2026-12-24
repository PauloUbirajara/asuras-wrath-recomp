// Controls > Setup: maps a controller SDL reads wrongly. Each control is a
// row (A, B, ..., Left stick up, ...) with the raw joystick input SDL sees
// for it (button, hat or axis half); Set listens for the next one pressed
// (10 s, as the keyboard's bindings), and Start setup goes through them all
// in turn. Every answer is saved at once as an SDL gamepad mapping for that
// controller model (input/controller_mappings.h), used by the launcher and
// the game alike.
// Desktop only: Android has its own (ControllerSetup.kt, from Android's input
// events), as the game's menu there is the app's.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <SDL3/SDL_joystick.h>
#include <imgui.h>

#include "pad_style.h"

namespace asura::ui {

class ControllerSetup {
 public:
  ControllerSetup();
  ~ControllerSetup();
  ControllerSetup(const ControllerSetup&) = delete;
  ControllerSetup& operator=(const ControllerSetup&) = delete;

  // The tab's contents.
  void Draw(float scale);
  // PlayStation 3 button prompts chosen: the PlayStation names.
  // Whose names the rows and prompts use (pad_style.h).
  void SetStyle(const PadStyle& style) { style_ = &style; }
  // Draws a step's row: its control's art (pad_remap.h PadControl, kGuideArt
  // for Guide), name and input (tone 0 set, 1 none, 2 listening); true when
  // clicked. The launcher's (its boxed rows, the pictures); else a table.
  static constexpr int kGuideArt = 100;
  // A stick's direction: kStickArt + (4 for the right stick) + 0 up, 1 down,
  // 2 left, 3 right.
  static constexpr int kStickArt = 110;
  // Step s's art id (the above, or the PadControl).
  static int StepArt(int step);
  // Draws an art id (StepArt) on a square side wide at p: the listen
  // dialog's picture of what to press. The launcher's; else none.
  using ArtFn = std::function<void(int art, ImVec2 p, float side)>;
  void SetArt(ArtFn art) { art_ = std::move(art); }
  using RowFn = std::function<bool(int control, const char* name, const std::string& value, int tone)>;
  void SetRow(RowFn row) { row_ = std::move(row); }
  // Escape / Back: stops listening. True if it was.
  bool Back();
  bool Listening() const { return listening_ >= 0; }
  // Listening, or showing the answer just set (half a second, then until the
  // controller is let go): the menu doesn't get the controller meanwhile, so
  // the button just pressed doesn't click what the cursor is on.
  bool Busy() const { return Listening() || shown_set_; }

  static constexpr int kSteps = 25;
  static constexpr int kListenSeconds = 10;

 private:
  void Open(SDL_JoystickID id);
  void Close();
  void Load();
  void RecordRest();
  void Listen(int step, bool sequence);
  void Capture();
  void DrawListenDialog(float scale);
  bool Released() const;
  void Set(int step, const std::string& input);
  std::string Mapping() const;

  bool subsystem_ = false;
  SDL_JoystickID chosen_ = 0;
  SDL_Joystick* joystick_ = nullptr;
  std::string guid_;
  std::string name_;
  bool saved_ = false;                      // controller_mappings.txt has this model
  std::vector<int16_t> rest_;               // axes at rest
  std::array<std::string, kSteps> inputs_;  // per step: "b0", "h0.1", "+a2", "a5", "" unset
  std::string extra_;                       // the mapping's other fields (guide, platform, ...)
  int listening_ = -1;                      // the step listened for
  const PadStyle* style_ = &PadStyleFor(false);
  const char* StepLabel(int step) const;    // English; T() translates
  const char* StepPrompt(int step) const;
  bool sequence_ = false;                   // Start setup: then the next step
  uint64_t listen_since_ = 0;
  uint64_t gap_until_ = 0;
  bool shown_set_ = false;                  // the "Set" dialog after the last answer
  uint64_t shown_set_until_ = 0;                  // after an answer: nothing read until then
  bool armed_ = false;                      // everything let go since listening began
  std::string pending_button_;              // a trigger's button, kept briefly for an axis
  uint64_t pending_since_ = 0;
  std::string message_;
  RowFn row_;
  ArtFn art_;
  std::string last_set_;  // "A: Button 0", the latest answer (shown in the dialog)
  uint64_t last_set_at_ = 0;
};

}  // namespace asura::ui
