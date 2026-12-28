// Nearest, sharp bilinear and bicubic (Catmull-Rom): one shader,
// shaders/upscalers/classic.frag, picked by its mode constant.
#include "upscale_filter.h"

namespace mantra {
namespace {

const uint32_t kClassicFs[] = {
#include "upscale_classic.frag.inc"
};

class ClassicFilter final : public UpscaleFilter {
 public:
  constexpr ClassicFilter(const char* name, uint32_t mode) : name_(name), mode_(mode) {}
  const char* Name() const override { return name_; }
  std::span<const uint32_t> Shader() const override { return kClassicFs; }
  void Constants(UpscaleConstants& c) const override { c.mode = mode_; }

 private:
  const char* name_;
  uint32_t mode_;
};

}  // namespace

const UpscaleFilter& NearestFilter() {
  static const ClassicFilter filter("nearest", 1);
  return filter;
}
const UpscaleFilter& SharpBilinearFilter() {
  static const ClassicFilter filter("sharp bilinear", 2);
  return filter;
}
const UpscaleFilter& BicubicFilter() {
  static const ClassicFilter filter("bicubic", 3);
  return filter;
}

}  // namespace mantra
