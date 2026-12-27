// The fights' prompts with the keyboard and mouse (qte_prompt_style.cpp).
//
// The player controller shows some prompts in fights (a counter: the
// prompt named "SnatchButton_<n>"; the finishing attack on a fallen enemy:
// "BCTargetComponent_<n>", the enemy's target; the stand-up attack, the burst), their button the player's action button
// (the heavy attack's...): with the pc scheme they are the fights' keys'
// (input/control_scheme.h); the QTEs' are the same keys. A four-button
// prompt, a fight's or a QTE's (the Buttons movie's diamond on a plate, the
// asked button lit), is shown, while the keyboard plays, as only its lit
// button, centred: one key, with the game's time ring around it when it has
// a time.
#pragma once

#include <cstdint>

struct PPCContext;

namespace asura::game {

#ifdef __ANDROID__
// The keyboard and mouse's: not on Android.
inline void QtePromptStyle(PPCContext&, uint8_t*, uint32_t) {}
inline bool FightPromptShown() { return false; }
#else
// From the Buttons movie's Advance (game thread): the prompts it shows.
void QtePromptStyle(PPCContext& ctx, uint8_t* base, uint32_t root);
// A fight's prompt is shown, and no QTE's (any thread).
bool FightPromptShown();
#endif

}  // namespace asura::game
