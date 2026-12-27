// Button prompts (Settings > Controls > Controller): the game's own Xbox 360
// glyphs, or PlayStation 3 ones.
//
// The Xbox 360 game already holds PS3 icons for the menus' help bar
// (BCGame.xxx Common_I61) and one HUD prompt (Huds_SF.xxx Huds_I67): atlases
// with the Xbox icons in one half, the PS3 ones in the other. The QTE prompts
// (Startup.xxx ButtonsXenon, UI_Xenon) have no PS3 version there; their PS3
// images (the PS3 Startup package's, same names and sizes) ship in
// assets/buttons/ps3. At game start, copies of those packages (uncompressed)
// are written to the cache folder with the PS3 icons in place, and swapped in
// like a translation's files.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace rex {
class Runtime;
}

namespace asura::game {

enum ButtonPrompts : uint32_t { kButtonsXbox360 = 0, kButtonsPs3 = 1 };

// The patched packages in `out_folder` (BCGame.xxx, Huds_SF.xxx, and
// Startup.xxx when `images` has the QTE images), rebuilt when the game's
// packages or the images changed. Returns their names; none (and why, in
// `error`) when they can't be made.
std::vector<std::string> BuildPs3ButtonPackages(const std::filesystem::path& game_data,
                            const std::filesystem::path& images,
                            const std::filesystem::path& out_folder, std::string* error);

// The PS3 QTE images: <exe dir>/assets/buttons/ps3.
std::filesystem::path Ps3ButtonImages();

// Call in OnPreLaunchModule, before FixGameToc.
void ApplyButtonPrompts(rex::Runtime* runtime, uint32_t prompts);

// Keyboard prompts: while the keyboard is in use (input/active_device.h) the
// prompts (the help bar's atlas, the HUD's LB, the QTE buttons) show the keys
// bound to their buttons (assets/buttons/keyboard), drawn over the game's art
// in the background, and swapped in by the renderer by content
// (mantra_set_texture_swaps). Call after ApplyButtonPrompts.
void StartKeyboardPrompts(rex::Runtime* runtime, uint32_t prompts);
// The binds changed: redraws the keys (in the background).
void RefreshKeyboardPrompts();
// A menu is up with the mouse pointing at it (input/keyboard_mouse.cpp): the
// help bar shows the mouse's buttons there (left A, it accepts; right B, it
// goes back), not the play's binds. Any thread.
void KeyboardPromptsOnMenu(bool menu);
// A fight's prompt is shown (a counter..., and no QTE's:
// game/qte_prompt_style.h): the QTE prompts show the fights' keys.
void KeyboardPromptsOnCounter(bool counter);
// A rail shooter plays (input/control_scheme.h's rail section): the HUD and
// help bar show its keys. Any thread.
void KeyboardPromptsOnRail(bool rail);
// A QTE's stick rotation is shown, turned by the mouse with the pc scheme
// (input/keyboard_mouse.cpp): its stick shows the mouse. Any thread.
void KeyboardPromptsOnRotate(bool rotate);

}  // namespace asura::game
