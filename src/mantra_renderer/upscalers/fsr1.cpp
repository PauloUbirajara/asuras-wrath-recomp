// AMD FidelityFX FSR 1: EASU enlarges, RCAS sharpens after it
// (shaders/upscalers/fsr1_easu.frag, fsr1_rcas.frag; fsr1/, MIT).
#include <cmath>

#include "upscale_filter.h"

namespace mantra {
namespace {

const uint32_t kEasuFs[] = {
#include "upscale_fsr1_easu.frag.inc"
};
const uint32_t kRcasFs[] = {
#include "upscale_fsr1_rcas.frag.inc"
};

class Rcas final : public UpscaleFilter {
 public:
  const char* Name() const override { return "FSR 1 RCAS"; }
  std::span<const uint32_t> Shader() const override { return kRcasFs; }
  void Constants(UpscaleConstants& c) const override {
    // FsrRcasCon: sharpness in stops below the most (0); 1 -> 0, 0.5 -> 1.
    c.con[0][0] = FloatBits(std::exp2(-2.0f * (1.0f - c.sharpness)));
  }
};

class Easu final : public UpscaleFilter {
 public:
  const char* Name() const override { return "FSR 1"; }
  std::span<const uint32_t> Shader() const override { return kEasuFs; }
  void Constants(UpscaleConstants& c) const override {
    // FsrEasuCon (ffx_fsr1.h): the whole source image is the viewport.
    const float in_w = c.src_size[0], in_h = c.src_size[1];
    const float out_w = c.dst_size[0], out_h = c.dst_size[1];
    c.con[0][0] = FloatBits(in_w / out_w);
    c.con[0][1] = FloatBits(in_h / out_h);
    c.con[0][2] = FloatBits(0.5f * in_w / out_w - 0.5f);
    c.con[0][3] = FloatBits(0.5f * in_h / out_h - 0.5f);
    c.con[1][0] = FloatBits(1.0f / in_w);
    c.con[1][1] = FloatBits(1.0f / in_h);
    c.con[1][2] = FloatBits(1.0f / in_w);
    c.con[1][3] = FloatBits(-1.0f / in_h);
    c.con[2][0] = FloatBits(-1.0f / in_w);
    c.con[2][1] = FloatBits(2.0f / in_h);
    c.con[2][2] = FloatBits(1.0f / in_w);
    c.con[2][3] = FloatBits(2.0f / in_h);
    c.con[3][0] = FloatBits(0.0f);
    c.con[3][1] = FloatBits(4.0f / in_h);
  }
  float Sharpness(float slider, bool) const override { return slider; }
  const UpscaleFilter* Sharpener() const override { return &rcas_; }

 private:
  Rcas rcas_;
};

}  // namespace

const UpscaleFilter& Fsr1Filter() {
  static const Easu filter;
  return filter;
}

}  // namespace mantra
