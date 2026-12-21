#include "controller_setup.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <imgui.h>

#include "../input/controller_mappings.h"
#include "launcher_text.h"

namespace asura::ui {
namespace {

enum class Kind { kButton, kTrigger, kStick };

struct Step {
  const char* field;   // SDL mapping output ("-lefty": the left stick's up half)
  const char* label;   // the row (translated, launcher_text.cpp)
  const char* prompt;  // while listening (translated)
  Kind kind;
};

// With PlayStation 3 button prompts: the rows' and prompts' PlayStation
// names, in kStepList order (null: as above).
struct PsStep {
  const char* label;
  const char* prompt;
};
constexpr PsStep kPsSteps[] = {
    {"Cross", "Press Cross (the bottom face button)"},
    {"Circle", "Press Circle (the right face button)"},
    {"Square", "Press Square (the left face button)"},
    {"Triangle", "Press Triangle (the top face button)"},
    {"L1", nullptr}, {"R1", nullptr}, {"L2", nullptr}, {"R2", nullptr},
    {"Select", nullptr}, {nullptr, nullptr}, {"L3", nullptr}, {"R3", nullptr},
    {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr},
    {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr},
    {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr},
    {"PS", "Press the PS button"},
};

constexpr Step kStepList[] = {
    {"a", "A", "Press A (the bottom face button)", Kind::kButton},
    {"b", "B", "Press B (the right face button)", Kind::kButton},
    {"x", "X", "Press X (the left face button)", Kind::kButton},
    {"y", "Y", "Press Y (the top face button)", Kind::kButton},
    {"leftshoulder", "Left shoulder", "Press the left bumper (LB / L1)", Kind::kButton},
    {"rightshoulder", "Right shoulder", "Press the right bumper (RB / R1)", Kind::kButton},
    {"lefttrigger", "Left trigger", "Pull the left trigger (LT / L2)", Kind::kTrigger},
    {"righttrigger", "Right trigger", "Pull the right trigger (RT / R2)", Kind::kTrigger},
    {"back", "Back", "Press Back (Select, View, Share)", Kind::kButton},
    {"start", "Start", "Press Start (Menu, Options)", Kind::kButton},
    {"leftstick", "Left stick press", "Click the left stick in (L3)", Kind::kButton},
    {"rightstick", "Right stick press", "Click the right stick in (R3)", Kind::kButton},
    {"dpup", "D-pad up", "Press up on the D-pad", Kind::kButton},
    {"dpdown", "D-pad down", "Press down on the D-pad", Kind::kButton},
    {"dpleft", "D-pad left", "Press left on the D-pad", Kind::kButton},
    {"dpright", "D-pad right", "Press right on the D-pad", Kind::kButton},
    {"-lefty", "Left stick up", "Push the left stick up", Kind::kStick},
    {"+lefty", "Left stick down", "Push the left stick down", Kind::kStick},
    {"-leftx", "Left stick left", "Push the left stick left", Kind::kStick},
    {"+leftx", "Left stick right", "Push the left stick right", Kind::kStick},
    {"-righty", "Right stick up", "Push the right stick up", Kind::kStick},
    {"+righty", "Right stick down", "Push the right stick down", Kind::kStick},
    {"-rightx", "Right stick left", "Push the right stick left", Kind::kStick},
    {"+rightx", "Right stick right", "Push the right stick right", Kind::kStick},
    // Last: the game has no use for it (Controls > Controller > Menu button can).
    {"guide", "Guide", "Press Guide (the Xbox, PS or Home button)", Kind::kButton},
};
static_assert(std::size(kStepList) == ControllerSetup::kSteps);

// The control's names on each family of controller, for the listening
// dialog (null: the prompt says it all, as for the D-pad and sticks).
struct Names {
  const char* xbox;
  const char* playstation;
};
constexpr Names kNames[] = {
    {"A", "Cross"}, {"B", "Circle"}, {"X", "Square"}, {"Y", "Triangle"},
    {"LB", "L1"}, {"RB", "R1"}, {"LT", "L2"}, {"RT", "R2"},
    {"View / Back", "Share / Select"}, {"Menu / Start", "Options / Start"},
    {"LS", "L3"}, {"RS", "R3"},
    {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr},
    {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr},
    {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {nullptr, nullptr},
    {"Xbox button", "PS button"},
};
static_assert(std::size(kNames) == ControllerSetup::kSteps);

constexpr int kPressed = 16384;  // an axis this far from rest counts
constexpr int kLetGo = 8000;     // and back within this, let go

}  // namespace

const char* ControllerSetup::StepLabel(int s) const {
  if (ps_ && s < int(std::size(kPsSteps)) && kPsSteps[s].label) return kPsSteps[s].label;
  return kStepList[s].label;
}

const char* ControllerSetup::StepPrompt(int s) const {
  if (ps_ && s < int(std::size(kPsSteps)) && kPsSteps[s].prompt) return kPsSteps[s].prompt;
  return kStepList[s].prompt;
}

namespace {

int StepOf(std::string_view field) {
  for (int s = 0; s < ControllerSetup::kSteps; ++s) {
    if (field == kStepList[s].field) return s;
  }
  return -1;
}

// "b3" -> "Button 3", "h0.1" -> "Hat 0 up", "+a2" -> "Axis 2 +", "a5" -> "Axis 5".
std::string Describe(const std::string& input) {
  if (input.empty()) return T("Not set");
  char text[64];
  if (input[0] == 'b') {
    std::snprintf(text, sizeof(text), T("Button %s"), input.c_str() + 1);
  } else if (input[0] == 'h') {
    const int mask = std::atoi(input.c_str() + input.find('.') + 1);
    const char* dir = mask == SDL_HAT_UP ? "up" : mask == SDL_HAT_DOWN ? "down"
                    : mask == SDL_HAT_LEFT ? "left" : "right";
    std::snprintf(text, sizeof(text), "%s %s %s", T("Hat"),
                  input.substr(1, input.find('.') - 1).c_str(), T(dir));
  } else {
    const bool half = input[0] == '+' || input[0] == '-';
    std::snprintf(text, sizeof(text), "%s %s%s%s", T("Axis"),
                  input.substr(half ? 2 : 1).c_str(), half ? " " : "",
                  half ? std::string(1, input[0]).c_str() : "");
  }
  return text;
}

std::string GuidOf(SDL_JoystickID id) {
  char text[64] = {};
  SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), text, sizeof(text));
  return text;
}

}  // namespace

ControllerSetup::ControllerSetup() {
  subsystem_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
}

ControllerSetup::~ControllerSetup() {
  Close();
  if (subsystem_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

void ControllerSetup::Open(SDL_JoystickID id) {
  if (joystick_ && SDL_GetJoystickID(joystick_) == id) return;
  Close();
  joystick_ = SDL_OpenJoystick(id);
  chosen_ = id;
  guid_ = GuidOf(id);
  const char* name = SDL_GetJoystickNameForID(id);
  name_ = name ? name : "Controller";
  std::replace(name_.begin(), name_.end(), ',', ' ');
  RecordRest();
  Load();
}

void ControllerSetup::Close() {
  if (joystick_) SDL_CloseJoystick(joystick_);
  joystick_ = nullptr;
  listening_ = -1;
  sequence_ = false;
}

void ControllerSetup::RecordRest() {
  if (!joystick_) return;
  rest_.assign(std::max(0, SDL_GetNumJoystickAxes(joystick_)), 0);
  for (size_t a = 0; a < rest_.size(); ++a) rest_[a] = SDL_GetJoystickAxis(joystick_, int(a));
}

// The rows from the mapping SDL uses now (the saved setup, its database's,
// or none): whole stick axes split into their halves.
void ControllerSetup::Load() {
  inputs_.fill({});
  extra_.clear();
  saved_ = !input::SavedControllerMapping(guid_).empty();
  char* mapping = SDL_GetGamepadMappingForID(chosen_);
  if (!mapping) return;
  std::string_view rest(mapping);
  for (int skip = 0; skip < 2 && !rest.empty(); ++skip) {  // GUID, name
    const size_t comma = rest.find(',');
    rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
  }
  while (!rest.empty()) {
    const size_t comma = rest.find(',');
    const std::string_view field = rest.substr(0, comma);
    rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
    const size_t colon = field.find(':');
    if (field.empty() || colon == std::string_view::npos) continue;
    const std::string key(field.substr(0, colon));
    const std::string value(field.substr(colon + 1));
    if (const int s = StepOf(key); s >= 0) {
      inputs_[s] = value;
      continue;
    }
    const bool stick = key == "leftx" || key == "lefty" || key == "rightx" || key == "righty";
    if (stick && value.size() >= 2 && value[0] == 'a') {
      const bool inverted = value.back() == '~';
      const std::string axis = value.substr(1, value.size() - 1 - (inverted ? 1 : 0));
      inputs_[StepOf("-" + key)] = (inverted ? "+a" : "-a") + axis;
      inputs_[StepOf("+" + key)] = (inverted ? "-a" : "+a") + axis;
      continue;
    }
    extra_ += std::string(field) + ",";
  }
  SDL_free(mapping);
}

void ControllerSetup::Listen(int step, bool sequence) {
  listening_ = step;
  gap_until_ = 0;
  shown_set_ = false;
  sequence_ = sequence;
  listen_since_ = SDL_GetTicks();
  armed_ = false;
  pending_button_.clear();
  message_.clear();
}

bool ControllerSetup::Released() const {
  for (int b = 0; b < SDL_GetNumJoystickButtons(joystick_); ++b) {
    if (SDL_GetJoystickButton(joystick_, b)) return false;
  }
  for (int h = 0; h < SDL_GetNumJoystickHats(joystick_); ++h) {
    if (SDL_GetJoystickHat(joystick_, h) != SDL_HAT_CENTERED) return false;
  }
  for (size_t a = 0; a < rest_.size(); ++a) {
    if (std::abs(SDL_GetJoystickAxis(joystick_, int(a)) - rest_[a]) > kLetGo) return false;
  }
  return true;
}

// One answer, saved at once. An input another control had is taken from it.
void ControllerSetup::Set(int step, const std::string& input) {
  for (auto& other : inputs_) {
    if (other == input) other.clear();
  }
  inputs_[step] = input;
  if (input::SaveControllerMapping(guid_, Mapping())) {
    saved_ = true;
  } else {
    message_ = T("Couldn't save the setup.");
  }
}

void ControllerSetup::Capture() {
  const uint64_t now = SDL_GetTicks();
  // A second between answers: a stick still swinging back (or a trigger
  // letting go) isn't taken as the next control. Its 10 s start after.
  if (now < gap_until_) {
    listen_since_ = now;
    armed_ = false;
    return;
  }
  if (now - listen_since_ > uint64_t(kListenSeconds) * 1000) {
    listening_ = -1;
    sequence_ = false;
    message_ = T("Nothing was pressed in 10 seconds: stopped.");
    return;
  }
  if (!armed_) {
    if (Released()) {
      armed_ = true;
    } else if (now - listen_since_ > 1500) {
      // An axis SDL hadn't read at the start (some report 0 until moved):
      // what the controller reads now, with no button held, is its rest.
      bool buttons = false;
      for (int b = 0; b < SDL_GetNumJoystickButtons(joystick_); ++b) {
        buttons |= SDL_GetJoystickButton(joystick_, b);
      }
      if (!buttons) {
        RecordRest();
        armed_ = true;
      }
    }
    return;
  }
  const Kind kind = kStepList[listening_].kind;
  std::string button, axis;
  for (int b = 0; b < SDL_GetNumJoystickButtons(joystick_) && button.empty(); ++b) {
    if (SDL_GetJoystickButton(joystick_, b)) button = "b" + std::to_string(b);
  }
  for (int h = 0; h < SDL_GetNumJoystickHats(joystick_) && button.empty(); ++h) {
    const Uint8 v = SDL_GetJoystickHat(joystick_, h);
    if (v == SDL_HAT_UP || v == SDL_HAT_DOWN || v == SDL_HAT_LEFT || v == SDL_HAT_RIGHT) {
      button = "h" + std::to_string(h) + "." + std::to_string(v);
    }
  }
  int best = kPressed;
  for (size_t a = 0; a < rest_.size(); ++a) {
    const int v = SDL_GetJoystickAxis(joystick_, int(a));
    const int moved = std::abs(v - rest_[a]);
    if (moved <= best) continue;
    best = moved;
    const std::string n = std::to_string(a);
    if (kind == Kind::kTrigger && rest_[a] < -kPressed) {
      axis = "a" + n;  // a trigger resting at one end: the whole axis
    } else if (kind == Kind::kTrigger && rest_[a] > kPressed) {
      axis = "a" + n + "~";
    } else {
      axis = (v > rest_[a] ? "+a" : "-a") + n;
    }
  }
  std::string got;
  if (kind == Kind::kButton) {
    got = !button.empty() ? button : axis;
  } else if (kind == Kind::kStick) {
    got = !axis.empty() ? axis : button;
  } else if (!axis.empty()) {
    got = axis;
  } else if (!button.empty()) {
    // A trigger may also send a button: wait a moment for its axis.
    if (pending_button_.empty()) {
      pending_button_ = button;
      pending_since_ = now;
    } else if (now - pending_since_ > 200) {
      got = pending_button_;
    }
  }
  if (got.empty()) return;
  const int step = listening_;
  Set(step, got);
  last_set_ = std::string(TPad(StepLabel(step))) + ": " + Describe(got);
  last_set_at_ = now;
  if (sequence_ && step + 1 < kSteps) {
    Listen(step + 1, true);
    gap_until_ = now + 1000;
  } else {
    if (sequence_) message_ = T("Done: every control is set.");
    listening_ = -1;
    sequence_ = false;
    shown_set_ = true;
    shown_set_until_ = now + 500;
  }
}

std::string ControllerSetup::Mapping() const {
  std::string out = guid_ + "," + name_ + ",";
  for (int s = 0; s < kSteps; ++s) {
    if (kStepList[s].kind == Kind::kStick || inputs_[s].empty()) continue;
    out += std::string(kStepList[s].field) + ":" + inputs_[s] + ",";
  }
  // A stick axis: whole when its two halves are one axis's, else by halves.
  for (const std::string stick : {"leftx", "lefty", "rightx", "righty"}) {
    const std::string& neg = inputs_[StepOf("-" + stick)];
    const std::string& pos = inputs_[StepOf("+" + stick)];
    if (neg.size() > 2 && pos.size() > 2 && neg.substr(1) == pos.substr(1) && neg[1] == 'a') {
      if (neg[0] == '-' && pos[0] == '+') {
        out += stick + ":a" + neg.substr(2) + ",";
        continue;
      }
      if (neg[0] == '+' && pos[0] == '-') {
        out += stick + ":a" + neg.substr(2) + "~,";
        continue;
      }
    }
    if (!neg.empty()) out += "-" + stick + ":" + neg + ",";
    if (!pos.empty()) out += "+" + stick + ":" + pos + ",";
  }
  return out + extra_;
}

bool ControllerSetup::Back() {
  shown_set_ = false;
  if (listening_ < 0) return false;
  listening_ = -1;
  sequence_ = false;
  return true;
}

// While listening: a dialog over the page saying which control to press
// (its Xbox and PlayStation names), the time left, and whether the
// controller must be let go of first. Closes itself when listening ends.
void ControllerSetup::DrawListenDialog(float scale) {
  constexpr const char* kId = "##setup_listen";
  if (Busy() && !ImGui::IsPopupOpen(kId)) ImGui::OpenPopup(kId);
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(560 * scale, viewport->Size.x * 0.9f), 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * scale, 22 * scale));
  // Light text on the dark dialog (the page's own text is dark, for its paper).
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.11f, 0.10f, 0.10f, 0.98f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.60f));
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.94f, 0.90f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.74f, 0.71f, 0.66f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.80f, 0.33f, 0.18f, 0.9f));
  // The bar's track and the buttons dark too, so the light text reads on them.
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.24f, 0.22f, 0.21f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.30f, 0.27f, 0.25f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.42f, 0.37f, 0.33f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.33f, 0.18f, 1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2.0f * scale);
  if (ImGui::BeginPopupModal(kId, nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoResize)) {
    if (!Busy()) {
      ImGui::CloseCurrentPopup();
    } else if (!Listening()) {
      // The answer just set, a moment, before the menu has the controller again.
      ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.5f);
      ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), T("Set %s"), last_set_.c_str());
      ImGui::PopFont();
      ImGui::Spacing();
      if (SDL_GetTicks() >= shown_set_until_) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", T("Let go of everything first."));
      } else {
        ImGui::TextUnformatted("");
      }
    } else {
      const int step = listening_;
      ImGui::PushTextWrapPos(0);
      if (sequence_) {
        ImGui::TextDisabled(T("Step %d of %d"), step + 1, kSteps);
      } else {
        ImGui::TextDisabled("%s", TPad(StepLabel(step)));
      }
      ImGui::Spacing();
      ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.5f);
      ImGui::TextUnformatted(T(StepPrompt(step)));
      ImGui::PopFont();
      if (const Names& n = kNames[step]; n.xbox) {
        ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.15f);
        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.55f, 1.0f), "Xbox: %s    PlayStation: %s",
                           T(n.xbox), T(n.playstation));
        ImGui::PopFont();
      }
      ImGui::Spacing();
      const uint64_t elapsed = SDL_GetTicks() - listen_since_;
      const uint64_t total = uint64_t(kListenSeconds) * 1000;
      const float left = elapsed >= total ? 0.0f : float(total - elapsed) / float(total);
      char seconds[32];
      std::snprintf(seconds, sizeof(seconds), T("%d s left"),
                    int((total - std::min(elapsed, total) + 999) / 1000));
      ImGui::ProgressBar(left, ImVec2(-FLT_MIN, 0), seconds);
      if (!armed_) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s",
                           T("Let go of everything first."));
      } else {
        ImGui::TextDisabled("%s", T("Waiting for the controller..."));
      }
      // The answer just given, while the next control is asked for.
      if (sequence_ && !last_set_.empty() && SDL_GetTicks() - last_set_at_ < 2500) {
        ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), T("Set %s"), last_set_.c_str());
      } else {
        ImGui::TextUnformatted("");
      }
      ImGui::PopTextWrapPos();
      ImGui::Spacing();
      const float w = 160 * scale;
      if (sequence_) {
        if (ImGui::Button(T("Skip"), ImVec2(w, 0))) {
          if (step + 1 < kSteps) {
            Listen(step + 1, true);
          } else {
            Back();
          }
        }
        ImGui::SameLine();
      }
      if (ImGui::Button(T("Stop"), ImVec2(w, 0))) Back();
      ImGui::SameLine();
      ImGui::TextDisabled("%s", "(Esc)");
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(10);
  ImGui::PopStyleVar();
}

void ControllerSetup::Draw(float scale) {
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(T("For a controller the game reads wrongly (a trigger moving the camera, a "
                           "stick doing nothing). Click Set next to a control and press it on the "
                           "controller, or Start setup to be asked for each in turn. Each waits 10 "
                           "seconds, and is saved at once."));
  ImGui::Spacing();
  if (!subsystem_) {
    ImGui::TextDisabled("%s", SDL_GetError());
    ImGui::PopTextWrapPos();
    return;
  }
  SDL_UpdateJoysticks();
  if (joystick_ && !SDL_JoystickConnected(joystick_)) {
    Close();
    message_ = T("The controller was disconnected.");
  }

  int count = 0;
  SDL_JoystickID* ids = SDL_GetJoysticks(&count);
  if (count == 0) {
    SDL_free(ids);
    Close();
    ImGui::TextDisabled("%s", T("No controller found. Connect one to set it up."));
    if (!message_.empty()) ImGui::TextUnformatted(message_.c_str());
    ImGui::PopTextWrapPos();
    return;
  }
  bool found = false;
  for (int i = 0; i < count; ++i) found |= ids[i] == chosen_;
  if (!found) chosen_ = ids[0];
  if (!joystick_ || SDL_GetJoystickID(joystick_) != chosen_) Open(chosen_);

  // The dropdown under its label (as on the launcher's other pages), the
  // whole line when that's narrower.
  ImGui::TextUnformatted(T("Controller"));
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x < 360 * scale ? -FLT_MIN : 360 * scale);
  ImGui::BeginDisabled(Listening());
  const char* current = SDL_GetJoystickNameForID(chosen_);
  if (ImGui::BeginCombo("##setup_pad", current ? current : "?")) {
    for (int i = 0; i < count; ++i) {
      const char* name = SDL_GetJoystickNameForID(ids[i]);
      ImGui::PushID(int(ids[i]));
      if (ImGui::Selectable(name ? name : "?", ids[i] == chosen_)) Open(ids[i]);
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  SDL_free(ids);
  ImGui::TextDisabled("%s", saved_ ? T("This controller uses your setup.")
                                   : T("This controller uses SDL's own mapping."));
  ImGui::Spacing();

  if (Listening() && joystick_) Capture();
  // The "Set" dialog: half a second, then until everything is let go.
  if (shown_set_ && (!joystick_ || (SDL_GetTicks() >= shown_set_until_ && Released()))) {
    shown_set_ = false;
  }

  DrawListenDialog(scale);
  if (Listening()) {
    ImGui::TextDisabled("%s", T("Waiting for the controller..."));
  } else {
    if (ImGui::Button(T("Start setup"))) Listen(0, true);
    if (saved_) {
      ImGui::SameLine();
      if (ImGui::Button(T("Forget my setup"))) {
        input::RemoveControllerMapping(guid_);
        saved_ = false;
        message_ = T("Forgotten: SDL's own mapping applies from the next start.");
      }
    }
  }
  if (!message_.empty()) ImGui::TextUnformatted(message_.c_str());
  ImGui::Spacing();

  if (ImGui::BeginTable("##setup_rows", 3, ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("##control", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##input", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##set", ImGuiTableColumnFlags_WidthFixed);
    for (int s = 0; s < kSteps; ++s) {
      ImGui::PushID(s);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(TPad(StepLabel(s)));
      ImGui::TableNextColumn();
      if (s == listening_) {
        ImGui::TextUnformatted("...");
      } else if (inputs_[s].empty()) {
        ImGui::TextDisabled("%s", Describe(inputs_[s]).c_str());
      } else {
        ImGui::TextUnformatted(Describe(inputs_[s]).c_str());
      }
      ImGui::TableNextColumn();
      if (ImGui::SmallButton(T("Set"))) Listen(s, false);
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::PopTextWrapPos();
}

}  // namespace asura::ui
