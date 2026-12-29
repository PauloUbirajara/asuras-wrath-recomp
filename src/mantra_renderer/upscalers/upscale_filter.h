#pragma once
// One upscaler filter (upscale_pass.h): a fragment shader drawn over the
// whole output, reading the picture through `src` (shaders/upscalers/
// common.glsl), with its push constants. One file per filter here, one
// shader per filter in shaders/upscalers/; UpscalePass keeps the pictures,
// pipelines and caching, and picks the filter for the chosen Upscaler
// (FilterFor). A new filter: a class here, its shader, its Upscaler value
// and launcher name, and a case in FilterFor.
#include <cstdint>
#include <cstring>
#include <span>

namespace mantra {

enum class Upscaler : uint32_t;

// Matches common.glsl's push constants.
struct UpscaleConstants {
  uint32_t con[4][4] = {};
  float src_size[2] = {};
  float dst_size[2] = {};
  uint32_t mode = 0;
  float sharpness = 0.0f;
  uint32_t pad[2] = {};
};
static_assert(sizeof(UpscaleConstants) == 96);

inline uint32_t FloatBits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, sizeof(u));
  return u;
}

class UpscaleFilter {
 public:
  // For logs.
  virtual const char* Name() const = 0;
  // The fragment shader's SPIR-V words.
  virtual std::span<const uint32_t> Shader() const = 0;
  // The filter's constants for a draw (src_size, dst_size and sharpness are
  // already set).
  virtual void Constants(UpscaleConstants& c) const {}
  // The sharpness used from the launcher's (0..1); `scene`: the game's scene
  // before its post-process (UpscalePass::Source). 0: the filter doesn't
  // sharpen.
  virtual float Sharpness(float slider, bool scene) const { return 0.0f; }
  // A second pass at the output size after this one, when sharpening (FSR
  // 1's RCAS); null: none.
  virtual const UpscaleFilter* Sharpener() const { return nullptr; }

 protected:
  ~UpscaleFilter() = default;
};

// The filters (upscalers/*.cpp).
const UpscaleFilter& NearestFilter();
const UpscaleFilter& SharpBilinearFilter();
const UpscaleFilter& BicubicFilter();
const UpscaleFilter& Fsr1Filter();  // EASU, then RCAS when sharpening
const UpscaleFilter& SgsrFilter();
const UpscaleFilter& NisFilter();
const UpscaleFilter& FxaaFilter();  // same size: UpscalePass::ApplyFxaa

// The filter enlarging with `mode`; null: bilinear (no pass).
const UpscaleFilter* FilterFor(Upscaler mode);

}  // namespace mantra
