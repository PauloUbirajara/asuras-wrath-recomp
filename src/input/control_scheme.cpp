// Keyboard and mouse control schemes (control_scheme.h).
#include "control_scheme.h"

#include <array>
#include <cstring>
#include <string_view>
#include <vector>

#include <rex/cvar.h>

#include "../game/camera.h"
#include "../game/game_state.h"
#include "../game/qte_prompt_style.h"

REXCVAR_DEFINE_STRING(mnk_scheme, "pc", "Input",
                      "Keyboard and mouse controls: pc (binds and mouse for each kind of play: "
                      "fights, rail shooters, QTEs; pc_* flags) or console (keybind_*: the "
                      "pad's buttons, one set)");

namespace asura::input {

const char* const kTargetFlags[kTargetCount] = {
    "keybind_a",            "keybind_b",             "keybind_x",
    "keybind_y",            "keybind_left_shoulder", "keybind_right_shoulder",
    "keybind_left_trigger", "keybind_right_trigger", "keybind_lstick_press",
    "keybind_rstick_press", "keybind_back",          "keybind_start",
    "keybind_guide",        "keybind_dpad_up",       "keybind_dpad_down",
    "keybind_dpad_left",    "keybind_dpad_right",    "keybind_lstick_up",
    "keybind_lstick_down",  "keybind_lstick_left",   "keybind_lstick_right",
    "keybind_rstick_up",    "keybind_rstick_down",   "keybind_rstick_left",
    "keybind_rstick_right",
};

namespace {

constexpr const char* kSectionNames[kSectionCount] = {"fight", "rail", "qte"};

// The pc scheme's default keys, by section (fight, rail, QTE); a control not
// listed has none (the guide).
struct PcDefault {
  Target target;
  const char* keys[kSectionCount];
};
constexpr PcDefault kPcDefaults[] = {
    {kA, {"Space", "Space", "S,Space"}},
    {kB, {"LMB", "E", "D"}},
    {kX, {"E", "LMB", "A"}},
    {kY, {"RMB", "RMB", "W,E"}},
    {kLB, {"Q", "Q", "Q"}},
    {kRB, {"Control", "Control", "Control"}},
    {kLT, {"Shift", "Shift", "Shift"}},
    {kRT, {"Tab", "Tab", "Tab"}},
    {kLS, {"F", "F", "F"}},
    {kRS, {"MMB", "MMB", ""}},
    {kBack, {"Backspace", "Backspace", "Backspace"}},
    {kStart, {"Return,Escape", "Return,Escape", "Return,Escape"}},
    {kUp, {"Up", "Up", "Up"}},
    {kDown, {"Down", "Down", "Down"}},
    {kLeft, {"Left", "Left", "Left"}},
    {kRight, {"Right", "Right", "Right"}},
    {kLUp, {"W", "W", "W"}},
    {kLDown, {"S", "S", "S"}},
    {kLLeft, {"A", "A", "A"}},
    {kLRight, {"D", "D", "D"}},
    // The mouse is the camera (fights, QTEs) or the aim (the left stick).
    {kRUp, {"", "", ""}},
    {kRDown, {"", "", ""}},
    {kRLeft, {"", "", ""}},
    {kRRight, {"", "", ""}},
};

std::string MakePcFlag(int section, int target) {
  if (target == kGuide) return {};
  return std::string("pc_") + kSectionNames[section] + "_" +
         (kTargetFlags[target] + std::strlen("keybind_"));
}

// The pc flags, registered as the others are (the command line, config
// files and launcher.cfg set them by name).
struct PcFlags {
  std::array<std::array<std::string, kTargetCount>, kSectionCount> names;
  std::array<std::array<std::string, kTargetCount>, kSectionCount> values;
  std::array<std::array<const char*, kTargetCount>, kSectionCount> defaults{};
  std::vector<rex::cvar::FlagRegistrar> registrars;

  PcFlags() {
    for (const PcDefault& d : kPcDefaults) {
      for (int s = 0; s < kSectionCount; ++s) defaults[s][d.target] = d.keys[s];
    }
    static const char* const kDescriptions[kSectionCount] = {
        "Keyboard and mouse, pc controls, in fights: the keys of ",
        "Keyboard and mouse, pc controls, in the rail shooters: the keys of ",
        "Keyboard and mouse, pc controls, during QTEs: the keys of "};
    for (int s = 0; s < kSectionCount; ++s) {
      for (int t = 0; t < kTargetCount; ++t) {
        names[s][t] = MakePcFlag(s, t);
        if (names[s][t].empty()) continue;
        const char* def = defaults[s][t] ? defaults[s][t] : "";
        values[s][t] = def;
        std::string* value = &values[s][t];
        registrars.emplace_back(rex::cvar::FlagEntry{
            names[s][t],
            rex::cvar::FlagType::String,
            "Input",
            kDescriptions[s] + std::string(kTargetFlags[t] + std::strlen("keybind_")),
            [value](std::string_view v) {
              *value = std::string(v);
              return true;
            },
            [value]() { return *value; },
            [](std::string_view) {},
            rex::cvar::Lifecycle::kHotReload,
            {},
            def,
            false});
      }
    }
  }
};
PcFlags& Flags() {
  static PcFlags flags;
  return flags;
}
// Registered at startup, before the command line is read.
[[maybe_unused]] const PcFlags& g_registered = Flags();

class ConsoleControls final : public ControlScheme {
 public:
  const char* Name() const override { return "console"; }
  int SetCount() const override { return 1; }
  int SetOf(Section) const override { return 0; }
  std::string Flag(int, Target target) const override { return kTargetFlags[target]; }
  MouseStick Mouse(int) const override { return MouseStick::kRight; }
  bool QteStickFaces() const override { return true; }
};

class PcControls final : public ControlScheme {
 public:
  const char* Name() const override { return "pc"; }
  int SetCount() const override { return kSectionCount; }
  int SetOf(Section section) const override { return int(section); }
  std::string Flag(int set, Target target) const override { return Flags().names[set][target]; }
  MouseStick Mouse(int set) const override {
    return Section(set) == Section::kRail ? MouseStick::kLeft : MouseStick::kRight;
  }
  bool QteStickFaces() const override { return false; }
};

}  // namespace

const char* SectionName(Section section) { return kSectionNames[int(section)]; }

Section CurrentSection() {
  // A fight's prompts (a counter, the attack on a fallen enemy) are the
  // fights' keys' (their button is the player's action button), not WASD's.
  if (game::QtePromptShown() && !game::FightPromptShown()) return Section::kQte;
  if (game::ShootingMode()) return Section::kRail;
  return Section::kFight;
}

const ControlScheme& ConsoleScheme() {
  static const ConsoleControls scheme;
  return scheme;
}

const ControlScheme& PcScheme() {
  static const PcControls scheme;
  return scheme;
}

const ControlScheme& ActiveScheme() {
  if (rex::cvar::GetFlagByName("mnk_mouse") == "true" &&
      rex::cvar::GetFlagByName("mnk_scheme") == "pc") {
    return PcScheme();
  }
  return ConsoleScheme();
}

std::string PcFlag(Section section, const char* keybind_flag) {
  for (int t = 0; t < kTargetCount; ++t) {
    if (std::string_view(kTargetFlags[t]) == keybind_flag) return Flags().names[int(section)][t];
  }
  return {};
}

std::string PromptKeys(const char* keybind_flag, bool qte) {
  const ControlScheme& scheme = ActiveScheme();
  for (int t = 0; t < kTargetCount; ++t) {
    if (std::string_view(kTargetFlags[t]) != keybind_flag) continue;
    const std::string flag =
        scheme.Flag(scheme.SetOf(qte ? Section::kQte : Section::kFight), Target(t));
    return flag.empty() ? std::string() : rex::cvar::GetFlagByName(flag);
  }
  return rex::cvar::GetFlagByName(keybind_flag);
}

const char* PcDefaultKeys(const std::string& flag) {
  if (flag.rfind("pc_", 0) != 0) return nullptr;
  const PcFlags& flags = Flags();
  for (int s = 0; s < kSectionCount; ++s) {
    for (int t = 0; t < kTargetCount; ++t) {
      if (flags.names[s][t] == flag) return flags.defaults[s][t] ? flags.defaults[s][t] : "";
    }
  }
  return nullptr;
}

}  // namespace asura::input
