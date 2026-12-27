#pragma once
// Keyboard and mouse control schemes (keyboard_mouse.cpp plays them):
//   - console: the keys are binds of the pad's buttons (keybind_*), one set
//     for the whole game; the mouse turns the camera (the right stick).
//   - pc: a set of binds for each kind of play (pc_<section>_<control>), with
//     the mouse where that play wants it:
//       fights: WASD the left stick, the mouse the camera (the right stick),
//         its buttons the attacks (left B, right the heavy one, Y);
//       rail shooters: the mouse moves the aim (the left stick, as WASD do),
//         left button the light shot (X), right the heavy one (Y), Shift the
//         overheat (LT), Tab the burst (RT), Space the dodge (A);
//       QTEs: WASD the face buttons by place (W Y, A X, S A, D B) and the
//         left stick, the mouse the camera, its buttons nothing, Tab the
//         burst (RT).
//     Those are the defaults; every key can be changed (launcher Controls).
// mnk_scheme picks one ("pc" by default); keyboard only plays the console's.
// The section: a QTE while its prompts show (the Buttons movie), a rail
// shooter while the player's controller is the shooters' (game/camera.h
// ShootingMode), else a fight.
#include <string>

namespace asura::input {

enum class Section { kFight, kRail, kQte };
constexpr int kSectionCount = 3;
const char* SectionName(Section section);  // "fight", "rail", "qte"
// The section on screen now (any thread).
Section CurrentSection();

// Where the mouse's movement goes.
enum class MouseStick { kNone, kLeft, kRight };

// The pad's controls, with their keybind_* flags (the SDK's names).
enum Target {
  kA, kB, kX, kY, kLB, kRB, kLT, kRT, kLS, kRS, kBack, kStart, kGuide,
  kUp, kDown, kLeft, kRight,
  kLUp, kLDown, kLLeft, kLRight, kRUp, kRDown, kRLeft, kRRight,
  kTargetCount
};
// A button (or trigger, or the d-pad), not a stick's direction.
constexpr bool IsButton(int target) { return target < kLUp; }
extern const char* const kTargetFlags[kTargetCount];

class ControlScheme {
 public:
  virtual ~ControlScheme() = default;
  virtual const char* Name() const = 0;  // mnk_scheme's value
  // The sections with binds of their own (1: one set for all).
  virtual int SetCount() const = 0;
  virtual int SetOf(Section section) const = 0;
  // The flag with a control's keys in a set ("" none).
  virtual std::string Flag(int set, Target target) const = 0;
  // Where the mouse's movement goes in a set (with the mouse mode).
  virtual MouseStick Mouse(int set) const = 0;
  // Keyboard only, during a QTE: the right stick's keys also press the face
  // buttons by place (I Y, J X, K A, L B).
  virtual bool QteStickFaces() const = 0;
};

const ControlScheme& ConsoleScheme();
const ControlScheme& PcScheme();
// The one in play: mnk_scheme's; the console's with the keyboard only.
const ControlScheme& ActiveScheme();

// The pc scheme's flag for a keybind_* flag in a section ("keybind_a",
// kRail: "pc_rail_a"); "" for none (the guide button).
std::string PcFlag(Section section, const char* keybind_flag);
// The keys a prompt shows for a keybind_* flag's control: the active
// scheme's, in fights or (qte) during QTEs.
std::string PromptKeys(const char* keybind_flag, bool qte);
// The pc flags' default keys; nullptr: not a pc flag.
const char* PcDefaultKeys(const std::string& flag);

}  // namespace asura::input
