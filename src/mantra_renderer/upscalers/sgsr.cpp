// Qualcomm Snapdragon Game Super Resolution 1 (shaders/upscalers/sgsr.frag;
// sgsr/, BSD-3).
#include "upscale_filter.h"

namespace mantra {
namespace {

const uint32_t kSgsrFs[] = {
#include "upscale_sgsr.frag.inc"
};

class Sgsr final : public UpscaleFilter {
 public:
  const char* Name() const override { return "SGSR"; }
  std::span<const uint32_t> Shader() const override { return kSgsrFs; }
};

}  // namespace

const UpscaleFilter& SgsrFilter() {
  static const Sgsr filter;
  return filter;
}

}  // namespace mantra
