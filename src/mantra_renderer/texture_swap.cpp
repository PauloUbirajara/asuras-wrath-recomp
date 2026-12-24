// Textures replaced by content (texture_swap.h).
#include "texture_swap.h"

#include <atomic>
#include <mutex>

#include "mantra_log.h"

namespace mantra::texture_swap {
namespace {
std::mutex g_mutex;
std::shared_ptr<const Set> g_set;
std::atomic<uint32_t> g_generation{0};
}  // namespace

uint32_t Generation() { return g_generation.load(std::memory_order_acquire); }

std::shared_ptr<const Set> Current() {
  std::lock_guard lock(g_mutex);
  return g_set;
}

}  // namespace mantra::texture_swap

void mantra_set_texture_swaps(const MantraTextureSwap* swaps, int count) {
  using namespace mantra::texture_swap;
  auto set = std::make_shared<Set>();
  for (int i = 0; swaps && i < count; ++i) {
    const MantraTextureSwap& s = swaps[i];
    if (!s.original || !s.replacement || !s.size) continue;
    Entry e;
    e.width = s.width, e.height = s.height;
    e.original.assign(s.original, s.original + s.size);
    e.replacement.assign(s.replacement, s.replacement + s.size);
    set->entries.push_back(std::move(e));
  }
  std::lock_guard lock(g_mutex);
  set->active = g_set && g_set->active;
  g_set = std::move(set);
  g_generation.fetch_add(1, std::memory_order_acq_rel);
}

void mantra_enable_texture_swaps(int on) {
  using namespace mantra::texture_swap;
  std::lock_guard lock(g_mutex);
  if (g_set && g_set->active == (on != 0)) return;
  auto set = g_set ? std::make_shared<Set>(*g_set) : std::make_shared<Set>();
  set->active = on != 0;
  g_set = std::move(set);
  MANTRA_DEBUG("texture swaps {}", on ? "on" : "off");
  g_generation.fetch_add(1, std::memory_order_acq_rel);
}
