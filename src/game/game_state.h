#pragma once
// Where the player is, for Discord's status (ui/discord_presence.h): taken
// from the map packages the game opens (BC-FrontEnd / BC-Menu, BC-ChapterMenu,
// BC-Collection, BC-S<stage>) and the Scaleform movies it draws (the pause
// menu, the options).

#include <cstdint>
#include <string>

namespace rex {
class Runtime;
}

namespace asura::game {

enum class Place {
  kStarting,     // logos, before the first menu
  kMainMenu,     // the title screen and its menus
  kEpisodeMenu,  // the episode select (ChapterMenu)
  kExtras,       // the collection (art, movies, trophies)
  kEpisode,      // playing an episode (stage)
  kCredits,      // the end credits
};

struct GameState {
  Place place = Place::kStarting;
  int stage = -1;        // with kEpisode: the stage id (0 = Episode 1, BC-S000; 10 = Episode 2, ...)
  bool options = false;  // the options screen is up
  bool paused = false;   // the pause menu is up
  uint32_t changes = 0;  // counts changes of place or stage
};

// Watches the game's map packages being opened (call once the game's files
// are in place, after every other replacement: OnPreLaunchModule).
void WatchMapLoads(rex::Runtime* runtime);

// A Scaleform movie drawn this frame (scaleform_layout.cpp's Display hook).
void NoteMovieDrawn(const std::string& name);

GameState CurrentGameState();

// QTE prompts (the Buttons movie's mc_ButtonBase clips) on screen, counted
// each time that movie is drawn (scaleform_layout.cpp's Display hook).
void NoteQtePrompts(int count);
// A QTE prompt shown within the last ~0.25 s (any thread).
bool QtePromptShown();

}  // namespace asura::game
