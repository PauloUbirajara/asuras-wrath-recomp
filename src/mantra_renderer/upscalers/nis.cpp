// NVIDIA Image Scaling's NVScaler, with its sharpening
// (shaders/upscalers/nis.frag; nis/, MIT).
#include <algorithm>

#include "upscale_filter.h"

namespace mantra {
namespace {

const uint32_t kNisFs[] = {
#include "upscale_nis.frag.inc"
};

class Nis final : public UpscaleFilter {
 public:
  const char* Name() const override { return "NIS"; }
  std::span<const uint32_t> Shader() const override { return kNisFs; }
  void Constants(UpscaleConstants& c) const override {
    const float in_w = c.src_size[0], in_h = c.src_size[1];
    const float out_w = c.dst_size[0], out_h = c.dst_size[1];
    const float sharpness = c.sharpness;
    // NVScalerUpdateConfig (NIS_Config.h), SDR: sharpness 0..1, the
    // slider's middle (0.5) NIS's default.
    const float slider = sharpness - 0.5f;
    const float max_scale = slider >= 0.0f ? 1.25f : 1.75f;
    const float min_scale = slider >= 0.0f ? 1.25f : 1.0f;
    const float limit_scale = slider >= 0.0f ? 1.25f : 1.0f;
    const float min_contrast = 2.0f, max_contrast = 10.0f;
    const float sharp_start = 0.45f, sharp_end = 0.9f;
    const float strength_min = std::max(0.0f, 0.4f + slider * min_scale * 1.2f);
    const float strength_max = 1.6f + slider * max_scale * 1.8f;
    const float limit_min = std::max(0.1f, 0.14f + slider * limit_scale * 0.32f);
    const float limit_max = 0.5f + slider * limit_scale * 0.6f;
    const float values[14] = {
        2.0f * 1127.0f / 1024.0f,             // kDetectRatio
        64.0f / 1024.0f,                      // kDetectThres
        min_contrast,                         // kMinContrastRatio
        1.0f / (max_contrast - min_contrast), // kRatioNorm
        1.0f,                                 // kContrastBoost
        1.0f / 255.0f,                        // kEps
        sharp_start,                          // kSharpStartY
        1.0f / (sharp_end - sharp_start),     // kSharpScaleY
        strength_min,                         // kSharpStrengthMin
        strength_max - strength_min,          // kSharpStrengthScale
        limit_min,                            // kSharpLimitMin
        limit_max - limit_min,                // kSharpLimitScale
        in_w / out_w,                         // kScaleX
        in_h / out_h,                         // kScaleY
    };
    for (int i = 0; i < 14; ++i) c.con[i / 4][i % 4] = FloatBits(values[i]);
  }
  // The finished frame only: in the game's scene its overshoot feeds the
  // bloom (sparkles), so there it only scales.
  float Sharpness(float slider, bool scene) const override { return scene ? 0.0f : slider; }
};

}  // namespace

const UpscaleFilter& NisFilter() {
  static const Nis filter;
  return filter;
}

}  // namespace mantra
