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

const char* DpadFor(const char* none, const char* const (&dirs)[4], int direction) {
  return direction >= 0 && direction < 4 ? dirs[direction] : none;
}

}  // namespace

// --- Xbox ----------------------------------------------------------------------

const char* XboxPadStyle::Short(int control) const {
  return control >= 0 && control < input::kPadControlCount ? kXboxShort[control] : "";
}

const char* XboxPadStyle::Art(int control) const {
  switch (control) {
    case input::kPadA: return "button_a";
    case input::kPadB: return "button_b";
    case input::kPadX: return "button_x";
    case input::kPadY: return "button_y";
    case input::kPadLB: return "lb";
    case input::kPadRB: return "rb";
    case input::kPadLT: return "lt";
    case input::kPadRT: return "rt";
    case input::kPadBack: return "back";
    case input::kPadStart: return "start";
    case input::kPadLS: return "stick_left";
    case input::kPadRS: return "stick_right";
    default: return nullptr;  // the D-pad: DpadArt
  }
}

const char* XboxPadStyle::DpadArt(int direction) const {
  static constexpr const char* kDirs[4] = {"dpad_up", "dpad_down", "dpad_left", "dpad_right"};
  return DpadFor("dpad", kDirs, direction);
}

// --- PlayStation ---------------------------------------------------------------

const char* PlayStationPadStyle::Rename(std::string_view xbox) const {
  static constexpr std::pair<std::string_view, const char*> kNames[] = {
      {"A", "Cross"},           {"B", "Circle"},           {"X", "Square"},
      {"Y", "Triangle"},        {"LB", "L1"},              {"RB", "R1"},
      {"LT", "L2"},             {"RT", "R2"},              {"Back", "Select"},
      {"LS", "L3"},             {"RS", "R3"},              {"Left shoulder", "L1"},
      {"Right shoulder", "R1"}, {"Left trigger", "L2"},    {"Right trigger", "R2"},
      {"Left stick press", "L3"}, {"Right stick press", "R3"},
  };
  for (const auto& [from, to] : kNames) {
    if (from == xbox) return to;
  }
  return nullptr;
}

const char* PlayStationPadStyle::Short(int control) const {
  const char* xbox = XboxPadStyle().Short(control);
  const char* ps = Rename(xbox);
  return ps ? ps : xbox;
}

const char* PlayStationPadStyle::Art(int control) const {
  switch (control) {
    case input::kPadA: return "ps_cross";
    case input::kPadB: return "ps_circle";
    case input::kPadX: return "ps_square";
    case input::kPadY: return "ps_triangle";
    case input::kPadLB: return "ps_l1";
    case input::kPadRB: return "ps_r1";
    case input::kPadLT: return "ps_l2";
    case input::kPadRT: return "ps_r2";
    case input::kPadBack: return "ps_select";
    case input::kPadStart: return "ps_start";
    case input::kPadLS: return "ps_l3";
    case input::kPadRS: return "ps_r3";
    default: return nullptr;
  }
}

const char* PlayStationPadStyle::DpadArt(int direction) const {
  static constexpr const char* kDirs[4] = {"ps_dpad_up", "ps_dpad_down", "ps_dpad_left",
                                           "ps_dpad_right"};
  return DpadFor("ps_dpad", kDirs, direction);
}

const PadStyle& PadStyleFor(bool playstation) {
  static const XboxPadStyle xbox;
  static const PlayStationPadStyle playstation_style;
  if (playstation) return playstation_style;
  return xbox;
}

}  // namespace asura::ui
