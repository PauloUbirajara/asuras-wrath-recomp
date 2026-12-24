#pragma once
// Game files the launcher and the toast use, extracted from the player's own
// copy of the game into the user's cache (never shipped):
//   - the UI fonts (UI_Fonts.MediumFont / TitleFont in Startup_LOC_INT.xxx)
//     as .awf files (format in tools/asset_extract.py, read by game_font.cpp);
//   - the achievement list and icons, from the title's XDBF resource inside
//     the encrypted default.xex.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace asura::ui {

// <XDG cache>/asura_wrath_recomp ("" without HOME / XDG_CACHE_HOME).
std::filesystem::path GameCacheRoot();
// Where extracted UI files go (<cache>/ui, searched by GameUiFile).
std::filesystem::path UiCacheDir();
// Where the achievement list goes (<cache>/achievements):
//   achievements.tsv  id, gamerscore, name, description, locked_description
//   <id>.png          icons
//   language          the XLanguage the strings are in
std::filesystem::path AchievementCacheDir();

// MediumFont.awf and TitleFont.awf into `out_dir`, with the localized copies
// (<name>_<lang>.awf, kGameFontLanguages) and fonts.version.
bool ExtractUiFonts(const std::filesystem::path& game_dir, const std::filesystem::path& out_dir,
                    std::string* error);
// Whether UiCacheDir() has this version's fonts (bump to re-extract).
inline constexpr const char* kUiFontsVersion = "2";
bool HaveExtractedUiFonts();

// The Progress page's art: each episode's round chapter-select picture
// (ChapterMenu_C01..C03_SF.xxx, and any ChapterMenu*.xxx an add-on in
// `dlc_dir` brings), as picture_S<id>.rgba ("RGBA", u32 width, u32 height,
// pixels) in ChapterArtDir(), and chapters.version.
std::filesystem::path ChapterArtDir();
bool ExtractChapterArt(const std::filesystem::path& game_dir, const std::filesystem::path& dlc_dir,
                       const std::filesystem::path& out_dir, std::string* error);
// 3: with cursor_game.rgba, the game's menu cursor (Startup.xxx Buttons_I4E).
inline constexpr const char* kChapterArtVersion = "3";
// Empty when `out_dir` (ChapterArtDir()) is up to date with these packages;
// else what chapters.version would say after extracting (to try each change once).
std::string ChapterArtWanted(const std::filesystem::path& game_dir,
                             const std::filesystem::path& dlc_dir);
std::string ChapterArtWanted(const std::filesystem::path& game_dir,
                             const std::filesystem::path& dlc_dir,
                             const std::filesystem::path& out_dir);
// "picture", and the episode's stage id (EpisodeInfo::id).
std::string ChapterArtName(const char* kind, int id);

// The achievement list in `language` (XLanguage; the game's default if it
// lacks that one) into `out_dir`.
bool ExtractAchievementList(const std::filesystem::path& game_dir,
                            const std::filesystem::path& out_dir, uint32_t language,
                            std::string* error);

// The language the cached list is in, 0 if there is none.
uint32_t CachedAchievementLanguage();

// Achievement unlocks (the SDK's .toml) belong to the profile, as on the
// console: <Files>/<xuid>/achievements/<title id>.toml, next to its saves, so
// deleting the profile's folder resets them. The game moves the SDK's shared
// <Files>/achievements/<title id>.toml there at start (UseProfileAchievements).
std::filesystem::path ProfileAchievementFile(const std::filesystem::path& files, uint64_t xuid,
                                             uint32_t title_id);
// The SDK's shared file (before the move).
std::filesystem::path SharedAchievementFile(const std::filesystem::path& files, uint32_t title_id);
// The unlock files for the launcher's list: each profile's in `files`, else the
// shared one (a game not started since the move).
std::vector<std::filesystem::path> AchievementUnlockFiles(const std::filesystem::path& files,
                                                          uint32_t title_id);

// The launcher's own record of the unlocks, next to the SDK's .toml and in its
// format (<title id>.launcher.toml): what the Achievements page and the pop-ups
// go by, and what Reset achievements clears. The SDK's file is the game's own
// and stays. The game fills it in (UseProfileAchievements), starting from a
// copy of the SDK's.
std::filesystem::path LauncherAchievementFile(const std::filesystem::path& sdk_toml);
// The file with a save's unlocks to show: the launcher's record, else the SDK's.
std::filesystem::path ShownAchievementFile(const std::filesystem::path& sdk_toml);
// [unlocked.<id>] / filetime = <FILETIME> entries: read (missing: none), written.
std::map<uint32_t, uint64_t> ReadUnlocks(const std::filesystem::path& toml);
bool WriteUnlocks(const std::filesystem::path& toml, const std::map<uint32_t, uint64_t>& unlocks);

}  // namespace asura::ui
