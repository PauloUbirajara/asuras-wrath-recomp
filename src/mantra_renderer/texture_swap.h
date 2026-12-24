#pragma once
// Textures the game side replaces by content (game/button_prompts.cpp: the
// button prompts drawn as keyboard keys while the keyboard is in use). Each
// swap is a texture's guest data (one level, as in memory: tiled, byte-swapped)
// and what to load in its place. A loaded texture whose base level equals an
// original loads the replacement instead while swaps are on; turning them on
// or off, or a new set, reloads those textures.
#include <cstdint>
#include <memory>
#include <vector>

#include "render_scale.h"  // MANTRA_EXPORT

struct MantraTextureSwap {
  const uint8_t* original;
  const uint8_t* replacement;
  uint32_t size;  // bytes of each (the base level, tiled)
  uint32_t width, height;
};

// Replaces the whole set (copied); count 0 clears it.
MANTRA_EXPORT void mantra_set_texture_swaps(const MantraTextureSwap* swaps, int count);
// Swaps on (nonzero) or off.
MANTRA_EXPORT void mantra_enable_texture_swaps(int on);

namespace mantra::texture_swap {

struct Entry {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> original, replacement;
};
struct Set {
  std::vector<Entry> entries;
  bool active = false;
};

// Goes up with every change; read it before Current().
uint32_t Generation();
// The set now (none before the first call).
std::shared_ptr<const Set> Current();

}  // namespace mantra::texture_swap
