// FXAA on the presented frame, same size in and out
// (shaders/upscalers/fxaa.frag; UpscalePass::ApplyFxaa).
#include "upscale_filter.h"

namespace mantra {
namespace {

const uint32_t kFxaaFs[] = {
#include "upscale_fxaa.frag.inc"
};

class Fxaa final : public UpscaleFilter {
 public:
  const char* Name() const override { return "FXAA"; }
  std::span<const uint32_t> Shader() const override { return kFxaaFs; }
};

}  // namespace

const UpscaleFilter& FxaaFilter() {
  static const Fxaa filter;
  return filter;
}

}  // namespace mantra
