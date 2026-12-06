// The game's graphics options (Settings > Graphics): quality levels and
// effects the player can turn off.
//
// Each is a [SystemSettings] value the game reads at start from its own config
// (Coalesced_<LANG>.bin, Xbox360-BCEngine.ini). When any differs from the
// game's, it is given a copy of the config with those values changed
// (ApplyGraphicsEffects), so a change applies the next time the game starts.
// launcher.cfg keeps them as quality_<key>=low|medium|high|ultra and
// fx_<key>=0/1; the Android launcher (LauncherActivity.kt) uses the same keys.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex {
class Runtime;
}

namespace asura::game {

struct GraphicsEffect {
  const char* key;             // launcher.cfg: fx_<key>
  const char* label;           // launcher text (translated in launcher_text.cpp)
  const char* ini_keys[3];     // [SystemSettings] switches it turns off
};

inline constexpr GraphicsEffect kGraphicsEffects[] = {
    {"bloom", "Bloom", {"Bloom"}},
    {"depth_of_field", "Depth of field (background blur)", {"DepthOfField"}},
    {"motion_blur", "Motion blur", {"MotionBlur", "MotionBlurPause"}},
    {"radial_blur", "Radial blur", {"AllowRadialBlur"}},
    {"ambient_occlusion", "Ambient occlusion", {"AmbientOcclusion"}},
    {"light_shafts", "Light shafts", {"bAllowLightShafts"}},
    {"lens_flares", "Lens flares", {"LensFlares"}},
    {"distortion", "Heat haze and distortion", {"Distortion", "FilteredDistortion"}},
};
inline constexpr size_t kGraphicsEffectCount = sizeof(kGraphicsEffects) / sizeof(kGraphicsEffects[0]);

// Quality levels, as launcher.cfg names them. High is the game's own (the
// Xbox 360's); Off and Ultra only where a setting has them.
enum QualityLevel : uint8_t { kQualityOff, kQualityLow, kQualityMedium, kQualityHigh, kQualityUltra };
inline constexpr const char* kQualityNames[] = {"off", "low", "medium", "high", "ultra"};
inline constexpr const char* kQualityLabels[] = {"Off", "Low", "Medium", "High (the game's)",
                                                 "Ultra"};

struct GraphicsQuality {
  const char* key;    // launcher.cfg: quality_<key>
  const char* label;  // launcher text (translated in launcher_text.cpp)
  const char* hint;
  uint8_t min_level, max_level;  // QualityLevel range offered
};

// Values per level in graphics_effects.cpp QualityValue.
inline constexpr GraphicsQuality kGraphicsQualities[] = {
    {"textures", "Texture detail",
     "Lower uses less graphics memory: textures load at half or a quarter of their size.",
     kQualityLow, kQualityHigh},
    {"filtering", "Texture filtering",
     "Anisotropic filtering: how sharp textures stay on surfaces seen at an angle (2x, 4x, 16x).",
     kQualityLow, kQualityUltra},
    {"models", "Model and particle detail",
     "Lower uses simpler character models (lower LOD), fewer particles and level details.",
     kQualityLow, kQualityHigh},
    {"draw_distance", "Draw distance",
     "How far away objects stop being drawn. Ultra draws them twice as far.", kQualityLow,
     kQualityUltra},
    {"shadows", "Shadow quality",
     "The resolution and smoothing of the dynamic shadows. Off leaves only the shadows baked "
     "into the levels.",
     kQualityOff, kQualityUltra},
};
inline constexpr size_t kGraphicsQualityCount =
    sizeof(kGraphicsQualities) / sizeof(kGraphicsQualities[0]);
inline constexpr size_t kShadowQuality = 4;  // kGraphicsQualities["shadows"]
static_assert(kGraphicsQualities[kShadowQuality].min_level == kQualityOff);

struct GraphicsOptions {
  uint32_t effects_off = 0;  // bit n = kGraphicsEffects[n] turned off
  uint8_t quality[kGraphicsQualityCount] = {kQualityHigh, kQualityHigh, kQualityHigh, kQualityHigh,
                                            kQualityHigh};
  // [TextureStreaming] PoolSize in MB (the game's: 160), or 0 to leave it.
  uint16_t texture_pool_mb = 0;
  // The sticks' axis bindings' DeadZone= in [Engine.PlayerInput] (the game's:
  // 0.3 left, 0.2 right, which held back small pushes on top of the
  // launcher's own deadzone), or below 0 to leave it. Set from launcher.cfg's
  // deadzone_left / deadzone_right, not from Settings > Graphics.
  float stick_deadzone[2] = {-1, -1};
  bool operator==(const GraphicsOptions&) const = default;
  // All as the game has them: nothing to patch.
  bool IsDefault() const { return *this == GraphicsOptions{}; }
};

// Call before the game reads its config (OnPreLaunchModule), after
// ApplyTranslation. Nothing to do when `options` are the game's. `language`:
// launcher.cfg's language= (a translation's config is the one patched).
void ApplyGraphicsEffects(rex::Runtime* runtime, const GraphicsOptions& options,
                          uint32_t language);

}  // namespace asura::game
