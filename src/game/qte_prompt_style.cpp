// The fights' and QTEs' prompts with the keyboard and mouse (qte_prompt_style.h).
#include "qte_prompt_style.h"

#include <atomic>
#include <cmath>
#include <chrono>
#include <map>
#include <set>
#include <string>

#include <rex/logging.h>

#include "button_prompts.h"
#include "gfx_script.h"
#include "../input/active_device.h"
#include "../input/control_scheme.h"

namespace asura::game {
namespace {

constexpr const char* kButtons = "_root.mcInst_Main.m_button";

// The game thread only.
struct Shown {
  int64_t at = 0;
  bool fight = false;  // a fight's prompt is shown
  bool other = false;  // and another QTE's
};
std::map<uint32_t, Shown> g_shown;  // by Buttons movie (the game keeps more than one)
std::map<uint32_t, std::set<std::string>> g_single;  // the prompts made one key, by movie
std::atomic<int64_t> g_fight_at{0};  // a fight's prompt alone was last shown
std::atomic<int64_t> g_mash_at{0}, g_rotate_at{0};  // a mash, a rotation prompt last shown
std::atomic<int> g_mash_button{-1};  // the mash prompt's button: 0 A, 1 B, 2 X, 3 Y

int64_t Now() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
int64_t Ms(int ms) {
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(ms))
      .count();
}

bool Wanted() {
  return input::LastInputDevice() == input::InputDevice::kKeyboard &&
         &input::ActiveScheme() == &input::PcScheme();
}

// The player controller's prompts (MakeButtonIconNameTag(<head>): "<head>_<n>"):
// a counter (ShowReactionSnatchButton), the stand-up attack
// (ToggleDispStandButton), the burst; and the finishing attack on a fallen
// enemy (StartFinishAttackButton), named after the enemy's target
// (BCTargetComponent_<n>). The QTEs' (Kismet's, the anims') have other names.
bool FightName(const std::string& name) {
  for (const char* head : {"SnatchButton_", "StandButton_", "BurstButton_", "BCTargetComponent_"}) {
    if (name.rfind(head, 0) == 0) return true;
  }
  return false;
}

// A four-button prompt (ButtonsCtrl.CreateButton4: m_button the plate BG4,
// then A4, B4, X4, Y4 about it; the asked one mc_Button_On, with its glow,
// the others mc_Button_Off; mcInst_Timer0 the time ring at the lit one) as
// only its lit button, centred. False while it isn't made yet (it opens
// with an animation).
bool MakeSingle(GfxScript& as, const std::string& inst, int& lit_out) {
  const std::string buttons = inst + ".m_button";
  if (int(as.Number(buttons + ".length", 0)) != 5) return false;
  const std::string plate = buttons + ".0";
  if (as.Number(plate + "._x", 1) != 0 || as.Number(plate + "._y", 1) != 0) return false;
  const std::string timer = inst + ".mcInst_Timer0";
  const bool timed = as.Get(timer).defined();
  double width[5] = {};
  int lit = -1;
  for (int j = 1; j < 5; ++j) {
    const std::string b = buttons + "." + std::to_string(j);
    width[j] = as.Number(b + "._width", 0);
    if (timed && as.Number(b + "._x", 1e9) == as.Number(timer + "._x", -1e9) &&
        as.Number(b + "._y", 1e9) == as.Number(timer + "._y", -1e9)) {
      lit = j;
    }
  }
  if (lit < 0) {  // the lit one is the larger (its glow), the others alike
    for (int j = 1; j < 5; ++j) {
      int same = 0, smaller = 0;
      for (int k = 1; k < 5; ++k) {
        if (k == j) continue;
        same += std::abs(width[k] - width[j]) < 0.5;
        smaller += width[k] + 0.5 < width[j];
      }
      if (same == 0 && smaller == 3) lit = j;
    }
  }
  if (lit < 0) return false;
  for (int j = 0; j < 5; ++j) {
    const std::string b = buttons + "." + std::to_string(j);
    if (j == lit) {
      as.Set(b + "._x", 0.0);
      as.Set(b + "._y", 0.0);
    } else {
      as.Set(b + "._visible", 0.0);
    }
  }
  if (timed) {
    as.Set(timer + "._x", 0.0);
    as.Set(timer + "._y", 0.0);
  }
  lit_out = lit;
  return true;
}

// What the prompt's items are (ButtonsBase.m_button): a mash (ButtonItemBarrage:
// its PlayEffect; m_labelName its button, "A" "B" "X" "Y"), a stick's rotation
// (ButtonItemRotate: m_dir, -1 or 1).
void LookAtItems(GfxScript& as, const std::string& inst, int& mash, bool& rotate) {
  const std::string items = inst + ".m_button";
  const int n = int(as.Number(items + ".length", 0));
  for (int j = 0; j < n && j < 8; ++j) {
    const std::string item = items + "." + std::to_string(j);
    if (as.Get(item + ".m_dir").defined()) {
      rotate = true;
    } else if (as.Get(item + ".PlayEffect").defined()) {
      const std::string label = as.Get(item + ".m_labelName").text;
      static constexpr const char* kLabels[4] = {"A", "B", "X", "Y"};
      for (int b = 0; b < 4; ++b) {
        if (label == kLabels[b]) mash = b;
      }
    }
  }
}

}  // namespace

void QtePromptStyle(PPCContext& ctx, uint8_t* base, uint32_t root) {
  // The prompts shown, by their names (ButtonsCtrl.m_button: {Tag, Inst}).
  GfxScript as(ctx, base, root);
  Shown& shown = g_shown[root];
  std::set<std::string>& single = g_single[root];
  shown = Shown{Now()};
  const bool want = Wanted();
  int mash = -1;
  bool rotate = false;
  const int count = int(as.Number(std::string(kButtons) + ".length", 0));
  for (int i = 0; i < count && i < 16; ++i) {
    const std::string entry = std::string(kButtons) + "." + std::to_string(i);
    const std::string name = as.Get(entry + ".Tag").text;
    const bool fight = FightName(name);
    (fight ? shown.fight : shown.other) = true;
    if (!fight) LookAtItems(as, entry + ".Inst", mash, rotate);
    int lit = 0;
    if (want && !single.count(name) && MakeSingle(as, entry + ".Inst", lit)) {
      single.insert(name);
      REXLOG_DEBUG("QTE prompts: {} as one key ({})", name, "?ABXY"[lit]);
    }
  }
  if (!count) single.clear();  // names come again (MakeButtonIconNameTag)
  bool fight = false, other = false;
  for (auto it = g_shown.begin(); it != g_shown.end();) {
    if (Now() - it->second.at > Ms(500)) {  // gone
      it = g_shown.erase(it);
      continue;
    }
    fight |= it->second.fight;
    other |= it->second.other;
    ++it;
  }
  if (fight && !other) g_fight_at.store(Now(), std::memory_order_relaxed);
  if (mash >= 0) {
    if (g_mash_button.exchange(mash) != mash) REXLOG_DEBUG("QTE prompts: a mash of {}", "ABXY"[mash]);
    g_mash_at.store(Now(), std::memory_order_relaxed);
  }
  if (rotate) {
    if (!RotatePromptShown()) REXLOG_DEBUG("QTE prompts: a stick's rotation");
    g_rotate_at.store(Now(), std::memory_order_relaxed);
  }
  KeyboardPromptsOnCounter(FightPromptShown());
  KeyboardPromptsOnRotate(RotatePromptShown());
}

int MashPromptButton() {
  const int64_t at = g_mash_at.load(std::memory_order_relaxed);
  return at && Now() - at < Ms(250) ? g_mash_button.load(std::memory_order_relaxed) : -1;
}

bool RotatePromptShown() {
  const int64_t at = g_rotate_at.load(std::memory_order_relaxed);
  return at && Now() - at < Ms(250);
}

bool FightPromptShown() {
  const int64_t at = g_fight_at.load(std::memory_order_relaxed);
  return at && Now() - at < Ms(250);
}

}  // namespace asura::game
