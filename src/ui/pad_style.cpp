#include "pad_style.h"

#include <utility>

#include "../input/pad_remap.h"

namespace asura::ui {

namespace {

// pad_remap.h PadControl order.
constexpr const char* kXboxShort[input::kPadControlCount] = {
    "A",  "B",  "X",  "Y",  "LB", "RB", "LT", "RT",
    "Back", "Start", "LS", "RS", "Up", "Down", "Left", "Right",
};

// Both families' art folders use these D-pad names.
const char* DpadArtFor(int direction) {
  static constexpr const char* kDirs[4] = {"dpad_up", "dpad_down", "dpad_left", "dpad_right"};
  return direction >= 0 && direction < 4 ? kDirs[direction] : "dpad";
}

template <size_t N>
const char* Lookup(const std::pair<std::string_view, const char*> (&table)[N], std::string_view key) {
  for (const auto& [from, to] : table) {
    if (from == key) return to;
  }
  return nullptr;
}

}  // namespace

// --- Xbox ----------------------------------------------------------------------

const char* XboxPadStyle::Short(int control) const {
  return control >= 0 && control < input::kPadControlCount ? kXboxShort[control] : "";
}

const char* XboxPadStyle::PrintedName(std::string_view xbox) const {
  static constexpr std::pair<std::string_view, const char*> kNames[] = {
      {"A", "A"},   {"B", "B"},   {"X", "X"},   {"Y", "Y"},
      {"Left shoulder", "LB"},    {"Right shoulder", "RB"},
      {"Left trigger", "LT"},     {"Right trigger", "RT"},
      {"Back", "View / Back"},    {"Start", "Menu / Start"},
      {"Left stick press", "LS"}, {"Right stick press", "RS"},
      {"Guide", "Xbox button"},
  };
  return Lookup(kNames, xbox);
}

const char* XboxPadStyle::Art(int control) const {
  switch (control) {
    case input::kPadA: return "a";
    case input::kPadB: return "b";
    case input::kPadX: return "x";
    case input::kPadY: return "y";
    case input::kPadLB: return "lb";
    case input::kPadRB: return "rb";
    case input::kPadLT: return "lt";
    case input::kPadRT: return "rt";
    case input::kPadBack: return "back";
    case input::kPadStart: return "start";
    case input::kPadLS: return "ls";
    case input::kPadRS: return "rs";
    default: return nullptr;  // the D-pad: DpadArt
  }
}

const char* XboxPadStyle::DpadArt(int direction) const { return DpadArtFor(direction); }

// --- PlayStation ---------------------------------------------------------------

const char* PlayStationPadStyle::Rename(std::string_view xbox) const {
  static constexpr std::pair<std::string_view, const char*> kNames[] = {
      {"A", "Cross"},           {"B", "Circle"},           {"X", "Square"},
      {"Y", "Triangle"},        {"LB", "L1"},              {"RB", "R1"},
      {"LT", "L2"},             {"RT", "R2"},              {"Back", "Select"},
      {"LS", "L3"},             {"RS", "R3"},              {"Left shoulder", "L1"},
      {"Right shoulder", "R1"}, {"Left trigger", "L2"},    {"Right trigger", "R2"},
      {"Left stick press", "L3"}, {"Right stick press", "R3"}, {"Guide", "PS"},
  };
  return Lookup(kNames, xbox);
}

const char* PlayStationPadStyle::PrintedName(std::string_view xbox) const {
  static constexpr std::pair<std::string_view, const char*> kNames[] = {
      {"A", "Cross"},           {"B", "Circle"},
      {"X", "Square"},          {"Y", "Triangle"},
      {"Left shoulder", "L1"},  {"Right shoulder", "R1"},
      {"Left trigger", "L2"},   {"Right trigger", "R2"},
      {"Back", "Share / Select"}, {"Start", "Options / Start"},
      {"Left stick press", "L3"}, {"Right stick press", "R3"},
      {"Guide", "PS button"},
  };
  return Lookup(kNames, xbox);
}

const char* PlayStationPadStyle::PressPrompt(std::string_view xbox) const {
  static constexpr std::pair<std::string_view, const char*> kPrompts[] = {
      {"A", "Press Cross (the bottom face button)"},
      {"B", "Press Circle (the right face button)"},
      {"X", "Press Square (the left face button)"},
      {"Y", "Press Triangle (the top face button)"},
      {"Guide", "Press the PS button"},
  };
  return Lookup(kPrompts, xbox);
}

const char* PlayStationPadStyle::Short(int control) const {
  const char* xbox = XboxPadStyle().Short(control);
  const char* ps = Rename(xbox);
  return ps ? ps : xbox;
}

const char* PlayStationPadStyle::Art(int control) const {
  switch (control) {
    case input::kPadA: return "cross";
    case input::kPadB: return "circle";
    case input::kPadX: return "square";
    case input::kPadY: return "triangle";
    case input::kPadLB: return "l1";
    case input::kPadRB: return "r1";
    case input::kPadLT: return "l2";
    case input::kPadRT: return "r2";
    case input::kPadBack: return "select";
    case input::kPadStart: return "start";
    case input::kPadLS: return "l3";
    case input::kPadRS: return "r3";
    default: return nullptr;
  }
}

const char* PlayStationPadStyle::DpadArt(int direction) const { return DpadArtFor(direction); }

const PadStyle& PadStyleFor(bool playstation) {
  static const XboxPadStyle xbox;
  static const PlayStationPadStyle playstation_style;
  if (playstation) return playstation_style;
  return xbox;
}

}  // namespace asura::ui
