#pragma once
// Discord status ("Rich Presence") while the game runs: where the player is
// (main menu, options, extras, episode select, Episode N and its title), from
// game/game_state.h. Talks to the Discord app on this PC over its local IPC
// socket / named pipe (no SDK, nothing sent anywhere else); nothing happens
// when Discord isn't running.
//
// Needs a Discord application ID: CMake -DASURA_DISCORD_CLIENT_ID=<id>, or
// the ASURA_DISCORD_CLIENT_ID environment variable (wins). Without one it is
// off. The application's Rich Presence art key "icon" is shown when uploaded.
#include <cstdint>
#include <filesystem>

namespace asura::ui {

// Starts updating the status (the game process; desktop only). `language`:
// the launcher's (an XLanguage), for the episode titles and the text.
void StartDiscordPresence(const std::filesystem::path& game_root, uint32_t language);
// Clears the status and stops.
void StopDiscordPresence();

}  // namespace asura::ui
