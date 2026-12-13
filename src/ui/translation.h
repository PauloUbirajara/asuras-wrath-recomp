#pragma once
// Fan translations the launcher offers as languages of their own (Settings >
// Language), shipped in assets/translations/<tag> (tools/make_ptbr_pack.py):
//   - Português (Brasil), language=9 in launcher.cfg (XLanguage 9 is
//     Portuguese, which the game doesn't have): the PT-BR translation by
//     XEX Brasil / Brazilian Warriors (joao13traducoes.com). It replaces the
//     Spanish files, so the game runs in Spanish with those files in place of
//     its own (asura::game::ApplyTranslation).
//   - Português (Brasil) - tradução própria, language=13 (past the real
//     XLanguages): the project's own PT-BR translation from the game's
//     English text (out/translation, tools/make_ptbr_hand_pack.py), folder
//     pt-BR-hand. Also over Spanish, as language 9.
//   - Русский, language=12 (XLanguage 12 is Russian): void2012's Russian
//     translation of the PS3 release (tools/make_ru_pack.py). It replaces the
//     English files and draws Cyrillic with redrawn Latin-1 glyphs, so the
//     game runs in English; TranslationText turns its text into Unicode.
// A translation folder holds game files at their paths in the game folder
// (BCGame/CookedXbox360/..., BCGame/Movies/...), achievements.tsv (id, name,
// description) and CREDITS.txt. DLC/<folder>/CookedXbox360/<file> replaces
// that file in each installed DLC package that has <folder> (DLCCOLLABO01,
// DLCBIGEXPAND, ...: the DLC's own .esn/.int text), when the game mounts it.

#include <cstdint>
#include <filesystem>
#include <string>

namespace asura::ui {

inline constexpr uint32_t kLanguagePortugueseBrazil = 9;
inline constexpr uint32_t kLanguageRussian = 12;
inline constexpr uint32_t kLanguagePortugueseBrazilHand = 13;
// Either Brazilian Portuguese translation (the launcher's own text is PT-BR for both).
inline bool IsPortugueseBrazil(uint32_t language) {
  return language == kLanguagePortugueseBrazil || language == kLanguagePortugueseBrazilHand;
}

// Whether `language` (launcher.cfg's language=) is one of the translations.
bool IsTranslation(uint32_t language);
// The XLanguage the game itself runs in for `language`: the one whose files a
// translation replaces, else `language`.
uint32_t GameLanguage(uint32_t language);
// The translation's folder (<exe dir>/assets/translations/<tag>), empty if
// `language` isn't one or it isn't installed.
std::filesystem::path TranslationDir(uint32_t language);
// A game file (relative to the game folder, "BCGame/CookedXbox360/...") as
// the game sees it in `language`: the translation's copy if it has one, else
// the game's own under `game_root`.
std::filesystem::path GameFileFor(const std::filesystem::path& game_root, uint32_t language,
                                  const std::filesystem::path& relative);
// Achievement `id`'s name and description in the translation (both empty if
// `language` isn't one or the list lacks it).
struct TranslatedAchievement {
  std::string name, description;
};
TranslatedAchievement TranslatedAchievementText(uint32_t language, uint32_t id);
// A string from the translation's game files (UTF-8) as Unicode text for the
// launcher's own fonts: the Russian patch's Latin-1 stand-ins become
// Cyrillic. Other languages' text is returned as it is.
std::string TranslationText(uint32_t language, const std::string& text);
// Who made the translation, for the launcher (empty if `language` isn't one).
const char* TranslationCredit(uint32_t language);

}  // namespace asura::ui
