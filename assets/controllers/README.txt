gamecontrollerdb.txt: SDL_GameControllerDB, the community list of SDL gamepad
mappings (https://github.com/mdqinc/SDL_GameControllerDB, commit e0e7f13),
under the zlib license in LICENSE.txt. The game merges it with the player's own
Controls > Setup mappings at startup (src/input/controller_mappings.cpp); the
player's lines come last, so they win. To update it, replace the file with the
repository's latest gamecontrollerdb.txt.
