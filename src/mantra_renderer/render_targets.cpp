#include "render_targets.h"
#include "mantra_log.h"
#include "fault_context.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include <rex/math.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/instance.h>
#include <rex/ui/vulkan/util.h>

namespace mantra {

namespace vk = rex::ui::vulkan;

namespace {

constexpr VkFormat kColor32Formats[] = {
    VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R16G16_SNORM,
    VK_FORMAT_R16G16_SFLOAT,  VK_FORMAT_R32_SFLOAT,
};
constexpr VkFormat kColor64Formats[] = {
    VK_FORMAT_R16G16B16A16_SFLOAT,
    VK_FORMAT_R16G16B16A16_SNORM,
    VK_FORMAT_R32G32_SFLOAT,
};

VkSampleCountFlagBits ToSampleCount(xenos::MsaaSamples msaa) {
  if (!RenderTargetPool::Msaa()) return VK_SAMPLE_COUNT_1_BIT;
  switch (msaa) {
    case xenos::MsaaSamples::k2X: return VK_SAMPLE_COUNT_2_BIT;
    case xenos::MsaaSamples::k4X: return VK_SAMPLE_COUNT_4_BIT;
    default: return VK_SAMPLE_COUNT_1_BIT;
  }
}

// Unpacked 16-bit fixed point (-32...32 on Xenos) clamped into SNORM's -1...1.
float Fixed16ToSnorm(uint16_t v) { return std::max(float(int16_t(v)) * (1.0f / 32767.0f), -1.0f); }

}  // namespace

// --- RenderTargetPool --------------------------------------------------------

bool RenderTargetPool::Initialize(const vk::VulkanDevice* device, RenderingBackend* rendering) {
  device_ = device;
  rendering_ = rendering;
  const auto& ifn = device->vulkan_instance()->functions();
  // MANTRA_DEPTH_FLOAT=1 skips D24 (what GPUs without it use), for depth
  // artifacts on one driver (Turnip on Adreno 7xx).
  const char* depth_float = std::getenv("MANTRA_DEPTH_FLOAT");
  const bool skip_d24 = depth_float && *depth_float && *depth_float != '0';
  if (skip_d24) MANTRA_INFO("MANTRA_DEPTH_FLOAT: 32-bit float depth");
  for (VkFormat candidate : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
    if (skip_d24 && candidate == VK_FORMAT_D24_UNORM_S8_UINT) continue;
    VkFormatProperties props = {};
    ifn.vkGetPhysicalDeviceFormatProperties(device->physical_device(), candidate, &props);
    if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
      depth_format_ = candidate;
      break;
    }
  }
  if (depth_format_ == VK_FORMAT_UNDEFINED) {
    MANTRA_ERROR("no supported depth/stencil format");
    return false;
  }
  bool snorm_renders = true;
  for (VkFormat snorm : {VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16A16_SNORM}) {
    VkFormatProperties props = {};
    ifn.vkGetPhysicalDeviceFormatProperties(device->physical_device(), snorm, &props);
    const VkFormatFeatureFlags needed =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
    snorm_renders = snorm_renders && (props.optimalTilingFeatures & needed) == needed;
  }
  fixed16_float_ = !snorm_renders;
  if (const char* env = std::getenv("MANTRA_FIXED16_FLOAT"); env && *env) {
    fixed16_float_ = *env != '0';
  }
  if (fixed16_float_) {
    MANTRA_INFO("16-bit fixed-point targets in fp16 ({})",
                snorm_renders ? "MANTRA_FIXED16_FLOAT" : "the GPU can't render to 16-bit SNORM");
  }
  return true;
}

void RenderTargetPool::Destroy(RenderTarget& rt) {
  const auto& dfn = device_->functions();
  for (auto& [format, view] : rt.views) {
    dfn.vkDestroyImageView(device_->device(), view, nullptr);
  }
  rt.views.clear();
  DestroyTrackedImage(device_, rt.image);
}

void RenderTargetPool::Shutdown() {
  if (!device_) {
    return;
  }
  for (auto& [hash, rt] : targets_) Destroy(*rt);
  for (auto& [frame, rt] : retired_) Destroy(*rt);
  for (auto& [hash, rt] : depth_twins_) Destroy(*rt);
  for (auto& [hash, rt] : work_twins_) Destroy(*rt);
  depth_twins_.clear();
  work_twins_.clear();
  on_work_twin_.clear();
  no_work_twin_.clear();
  targets_.clear();
  retired_.clear();
  device_ = nullptr;
}

bool RenderTargetPool::NativeHud() {
  static const bool native = [] {
    const char* env = std::getenv("MANTRA_NATIVE_HUD");
    return !env || std::strcmp(env, "0") != 0;
  }();
  return native;
}

bool RenderTargetPool::Msaa() {
  static const bool msaa = [] {
    const char* env = std::getenv("MANTRA_MSAA");
    return !env || std::strcmp(env, "0") != 0;
  }();
  return msaa;
}

const RenderTarget* RenderTargetPool::Current(const RtKey& key) const {
  const uint64_t hash = key.Hash();
  if (on_work_twin_.contains(hash)) {
    if (auto it = work_twins_.find(hash); it != work_twins_.end()) return it->second.get();
  }
  auto it = targets_.find(hash);
  return it != targets_.end() ? it->second.get() : nullptr;
}

RenderTarget* RenderTargetPool::WorkTwin(VkCommandBuffer cmd, const RtKey& key, uint64_t frame) {
  auto it = work_twins_.find(key.Hash());
  if (it != work_twins_.end() && it->second->image.rscale != RenderScaleUnits()) {
    retired_.emplace_back(frame, std::move(it->second));
    work_twins_.erase(it);
    it = work_twins_.end();
  }
  return it != work_twins_.end() ? it->second.get() : Create(cmd, key, false, true);
}

void RenderTargetPool::SetPresentation(const RtKey& key) {
  if (key.cls == RtClass::kColor32 && presentation_keys_.insert(key.Hash()).second) {
    MANTRA_INFO("render scale: base {} pitch {} is the presentation target (native resolution)",
                key.base_tiles, key.pitch_px);
  }
  // Presented while still on its work twin: the 7e3 scene was converted into
  // it for the picture itself, not borrowed for a mask (with the post effects
  // off the game tonemaps nothing and draws the HUD straight over the
  // converted scene), so the HUD went to the scaled twin. That target keeps
  // its native image from now on.
  if (on_work_twin_.contains(key.Hash()) && no_work_twin_.insert(key.Hash()).second) {
    MANTRA_INFO("render scale: base {} pitch {} presented from its work twin; staying native",
                key.base_tiles, key.pitch_px);
  }
}

// Widest guest pitch (pixels) always rendered at native scale.
constexpr uint32_t kNativePitchMax = 128;

uint32_t RenderTargetPool::ScaleFor(const RtKey& key) const {
  const uint32_t rscale = RenderScaleUnits();
  // Narrow targets hold data, not pictures: lookup tables (Episode 2's 16-wide
  // color grading LUT, whose half-scale copy blends neighbouring entries and
  // maps black to green), luminance reductions. Keep them texel-exact.
  if (key.pitch_px <= kNativePitchMax) {
    return kScaleOne;
  }
  if (rscale < kScaleOne && NativeHud() && key.cls == RtClass::kColor32 &&
      presentation_keys_.contains(key.Hash())) {
    return kScaleOne;
  }
  return rscale;
}

void RenderTargetPool::Collect(uint64_t completed_frame) {
  std::erase_if(retired_, [&](auto& entry) {
    if (entry.first > completed_frame) return false;
    Destroy(*entry.second);
    return true;
  });
}

VkFormat RenderTargetPool::HostColorFormat(xenos::ColorRenderTargetFormat format) {
  using F = xenos::ColorRenderTargetFormat;
  switch (format) {
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_GAMMA: return VK_FORMAT_R8G8B8A8_UNORM;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    // 7e3 has no host equivalent; fp16 keeps its range and precision.
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_16_16: return fixed16_float_ ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16_SNORM;
    case F::k_16_16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case F::k_32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case F::k_16_16_16_16:
      return fixed16_float_ ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R16G16B16A16_SNORM;
    case F::k_16_16_16_16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_32_32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
  }
  return VK_FORMAT_R8G8B8A8_UNORM;
}

RtClass RenderTargetPool::HostColorClass(xenos::ColorRenderTargetFormat format) {
  switch (HostColorFormat(format)) {
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R32G32_SFLOAT: return RtClass::kColor64;
    default: return RtClass::kColor32;
  }
}

RenderTarget* RenderTargetPool::GetColor(VkCommandBuffer cmd, uint32_t base_tiles,
                                         uint32_t pitch_px, xenos::MsaaSamples msaa,
                                         xenos::ColorRenderTargetFormat format, uint64_t frame,
                                         RenderTarget** convert_from) {
  RtKey key{base_tiles & (xenos::kEdramTileCount - 1), pitch_px, msaa, HostColorClass(format)};
  auto it = targets_.find(key.Hash());
  if (it != targets_.end() && it->second->image.rscale != ScaleFor(key)) {
    // Now native (SetPresentation): the old image may still be in flight.
    retired_.emplace_back(frame, std::move(it->second));
    targets_.erase(it);
    it = targets_.end();
  }
  RenderTarget* rt = it != targets_.end() ? it->second.get() : Create(cmd, key);
  if (!rt) {
    return nullptr;
  }
  const uint64_t hash = key.Hash();
  if (on_work_twin_.contains(hash)) {
    if (RenderTarget* twin = WorkTwin(cmd, key, frame)) {
      rt = twin;
    } else {
      on_work_twin_.erase(hash);
    }
  }
  RtKey other_key = key;
  other_key.cls = key.cls == RtClass::kColor32 ? RtClass::kColor64 : RtClass::kColor32;
  if (convert_from) {
    *convert_from = nullptr;
    RenderTarget* o = Current(other_key);
    if (o && o->use_serial > rt->use_serial) {
      // 32bpp after 7e3: the 7e3 bits. 7e3 after any 32bpp format: its bits as 7e3.
      if (key.cls == RtClass::kColor32 ? IsFloat7e3(o->last_format) : IsFloat7e3(format)) {
        // A native presentation target borrowed as the 7e3 scene's bits
        // (work twin): do that at the render scale. The native image misses
        // what the twin gets, so its next conversion copies every row.
        if (key.cls == RtClass::kColor32 && targets_.contains(hash) && rt == targets_.at(hash).get() &&
            !no_work_twin_.contains(hash) && o->dirty_rows && rt->image.rscale != RenderScaleUnits()) {
          if (RenderTarget* twin = WorkTwin(cmd, key, frame)) {
            rt->full_sync = true;
            twin->full_sync = true;
            rt = twin;
            on_work_twin_.insert(hash);
          }
        }
        *convert_from = o;
        FlushClears(cmd, *o);
      }
    }
  }
  // The 7e3 target is used again: the work in the twin is over (it was
  // converted from above if it's what the access needs).
  if (key.cls == RtClass::kColor64 && on_work_twin_.erase(other_key.Hash())) {
    if (auto t = work_twins_.find(other_key.Hash()); t != work_twins_.end()) {
      t->second->full_sync = true;
    }
  }
  // Kept for the pass (TakeClearsForPass), unless a conversion writes it first.
  if (!keep_clears_ || (convert_from && *convert_from)) FlushClears(cmd, *rt);
  rt->last_used_frame = frame;
  rt->use_serial = ++use_serial_;
  rt->last_format = format;
  return rt;
}

RenderTarget* RenderTargetPool::GetDepth(VkCommandBuffer cmd, uint32_t base_tiles,
                                         uint32_t pitch_px, xenos::MsaaSamples msaa,
                                         uint64_t frame, uint32_t rscale) {
  RtKey key{base_tiles & (xenos::kEdramTileCount - 1), pitch_px, msaa, RtClass::kDepth};
  RenderTarget* rt;
  if (rscale && rscale != ScaleFor(key)) {
    auto it = depth_twins_.find(key.Hash());
    rt = it != depth_twins_.end() ? it->second.get() : Create(cmd, key, true);
  } else {
    auto it = targets_.find(key.Hash());
    if (it != targets_.end() && it->second->image.rscale != ScaleFor(key)) {
      // The render scale changed (as GetColor): a depth buffer left at the old
      // scale would be left out of every pass, and models drawn without depth.
      retired_.emplace_back(frame, std::move(it->second));
      targets_.erase(it);
      it = targets_.end();
    }
    rt = it != targets_.end() ? it->second.get() : Create(cmd, key);
  }
  if (rt) {
    if (!keep_clears_) FlushClears(cmd, *rt);
    rt->last_used_frame = frame;
  }
  return rt;
}

RenderTarget* RenderTargetPool::FindColor(uint32_t base_tiles, uint32_t pitch_px,
                                          xenos::MsaaSamples msaa, RtClass cls) {
  RtKey key{base_tiles & (xenos::kEdramTileCount - 1), pitch_px, msaa, cls};
  if (on_work_twin_.contains(key.Hash())) {
    return Current(key);
  }
  auto it = targets_.find(key.Hash());
  if (it == targets_.end() || it->second->image.rscale != ScaleFor(key)) {
    return nullptr;
  }
  return it->second.get();
}

RenderTarget* RenderTargetPool::FindDepth(uint32_t base_tiles, uint32_t pitch_px,
                                          xenos::MsaaSamples msaa) {
  RtKey key{base_tiles & (xenos::kEdramTileCount - 1), pitch_px, msaa, RtClass::kDepth};
  auto it = targets_.find(key.Hash());
  if (it == targets_.end() || it->second->image.rscale != ScaleFor(key)) {
    return nullptr;
  }
  return it->second.get();
}

namespace {
// Samples per pixel along x and y in EDRAM (2x stacks vertically).
uint32_t SampleScaleX(xenos::MsaaSamples msaa) {
  return msaa == xenos::MsaaSamples::k4X ? 2 : 1;
}
uint32_t SampleScaleY(xenos::MsaaSamples msaa) {
  return msaa == xenos::MsaaSamples::k1X ? 1 : 2;
}
}  // namespace

std::vector<RenderTargetPool::Alias> RenderTargetPool::Aliases(const RenderTarget& rt,
                                                               const VkRect2D& rect,
                                                               std::optional<RtClass> cls) {
  std::vector<Alias> result;
  const RtClass alias_cls = cls.value_or(rt.key.cls);
  const uint32_t row_samples = rt.key.pitch_px * SampleScaleX(rt.key.msaa);
  const uint32_t sx0 = uint32_t(rect.offset.x) * SampleScaleX(rt.key.msaa);
  const uint32_t sy0 = uint32_t(rect.offset.y) * SampleScaleY(rt.key.msaa);
  const uint32_t sx1 = sx0 + rect.extent.width * SampleScaleX(rt.key.msaa);
  const uint32_t sy1 = sy0 + rect.extent.height * SampleScaleY(rt.key.msaa);
  for (auto& [hash, owned] : targets_) {
    RenderTarget* other = on_work_twin_.contains(hash) ? Current(owned->key) : owned.get();
    if (other == &rt || other->key.base_tiles != rt.key.base_tiles ||
        other->key.cls != alias_cls ||
        other->key.pitch_px * SampleScaleX(other->key.msaa) != row_samples) {
      continue;
    }
    const uint32_t ox = SampleScaleX(other->key.msaa), oy = SampleScaleY(other->key.msaa);
    const uint32_t x0 = sx0 / ox, y0 = sy0 / oy;
    const uint32_t x1 = std::min((sx1 + ox - 1) / ox, other->image.width);
    const uint32_t y1 = std::min((sy1 + oy - 1) / oy, other->image.height);
    if (x1 > x0 && y1 > y0) {
      result.push_back({other, {{int32_t(x0), int32_t(y0)}, {x1 - x0, y1 - y0}}});
    }
  }
  // Different layouts (pitch, samples per row or base): a rect covering whole
  // tile rows is a contiguous tile range; clear the same tiles in every other
  // overlapping target of the class (games clear one surface through
  // another, e.g. 2x MSAA at half pitch for a 1x full-pitch target).
  const bool is_64 = rt.key.cls == RtClass::kColor64;
  const uint32_t pitch_tiles = xenos::GetSurfacePitchTiles(rt.key.pitch_px, rt.key.msaa, is_64);
  const uint32_t tile_w = (xenos::kEdramTileWidthSamples >> (is_64 ? 1 : 0)) /
                          SampleScaleX(rt.key.msaa);
  const uint32_t tile_h = xenos::kEdramTileHeightSamples / SampleScaleY(rt.key.msaa);
  if (!pitch_tiles || rect.offset.x != 0 || rect.extent.width < pitch_tiles * tile_w ||
      rect.offset.y % tile_h || rect.extent.height % tile_h) {
    return result;
  }
  const uint32_t first = rt.key.base_tiles + uint32_t(rect.offset.y) / tile_h * pitch_tiles;
  const uint32_t last = std::min<uint32_t>(
      first + rect.extent.height / tile_h * pitch_tiles, xenos::kEdramTileCount);
  for (auto& [hash, owned] : targets_) {
    RenderTarget* other = on_work_twin_.contains(hash) ? Current(owned->key) : owned.get();
    if (other == &rt || other->key.cls != alias_cls) {
      continue;
    }
    bool listed = false;
    for (const Alias& a : result) listed |= a.rt == other;
    if (listed) {
      continue;
    }
    const uint32_t opt = xenos::GetSurfacePitchTiles(other->key.pitch_px, other->key.msaa, is_64);
    if (!opt) {
      continue;
    }
    const uint32_t otw = (xenos::kEdramTileWidthSamples >> (is_64 ? 1 : 0)) /
                         SampleScaleX(other->key.msaa);
    const uint32_t oth = xenos::kEdramTileHeightSamples / SampleScaleY(other->key.msaa);
    const uint32_t a = std::max(first, other->key.base_tiles);
    if (a >= last) {
      continue;
    }
    const uint32_t rel0 = a - other->key.base_tiles, rel1 = last - other->key.base_tiles;
    auto add = [&](uint32_t col0, uint32_t col1, uint32_t row0, uint32_t row1) {
      const uint32_t x0 = col0 * otw, x1 = std::min(col1 * otw, other->image.width);
      const uint32_t y0 = row0 * oth, y1 = std::min(row1 * oth, other->image.height);
      if (x1 > x0 && y1 > y0) {
        result.push_back({other, {{int32_t(x0), int32_t(y0)}, {x1 - x0, y1 - y0}}});
      }
    };
    const uint32_t r0 = rel0 / opt, c0 = rel0 % opt, r1 = rel1 / opt, c1 = rel1 % opt;
    if (r0 == r1) {
      add(c0, c1, r0, r0 + 1);
    } else {
      uint32_t full0 = r0;
      if (c0) {
        add(c0, opt, r0, r0 + 1);
        full0 = r0 + 1;
      }
      if (r1 > full0) add(0, opt, full0, r1);
      if (c1) add(0, c1, r1, r1 + 1);
    }
  }
  return result;
}

RenderTarget* RenderTargetPool::DepthTwin(const RenderTarget& rt) {
  if (rt.key.cls != RtClass::kDepth) return nullptr;
  auto it = depth_twins_.find(rt.key.Hash());
  return it != depth_twins_.end() && it->second.get() != &rt ? it->second.get() : nullptr;
}

RenderTarget* RenderTargetPool::Create(VkCommandBuffer cmd, const RtKey& key, bool twin,
                                       bool work) {
  // A depth twin is native while the pool's target is scaled; a work twin is
  // scaled while the pool's target is native.
  const uint32_t rscale = twin ? kScaleOne : work ? RenderScaleUnits() : ScaleFor(key);
  if (!key.pitch_px) {
    MANTRA_WARN_ONCE("render target with zero surface pitch");
    return nullptr;
  }
  const auto& props = device_->properties();
  // The image covers every EDRAM row reachable from the base tile, assuming
  // 32bpp (the larger height); 64bpp surfaces use the upper part.
  const uint32_t pitch_tiles = xenos::GetSurfacePitchTiles(key.pitch_px, key.msaa, false);
  const uint32_t tile_rows = (xenos::kEdramTileCount - key.base_tiles) / std::max(pitch_tiles, 1u);
  const uint32_t rows_log2 = key.msaa >= xenos::MsaaSamples::k2X ? 1 : 0;
  const uint32_t max_dim = std::min<uint32_t>(props.maxImageDimension2D, 2560);
  const uint32_t width = std::min(key.pitch_px, max_dim);
  const uint32_t height =
      std::clamp<uint32_t>((tile_rows * xenos::kEdramTileHeightSamples) >> rows_log2, 8, max_dim);
  const VkSampleCountFlagBits samples = ToSampleCount(key.msaa);

  auto rt = std::make_unique<RenderTarget>();
  rt->key = key;
  bool created;
  if (key.cls == RtClass::kDepth) {
    if (!(props.framebufferDepthSampleCounts & samples)) {
      MANTRA_WARN_ONCE("{}x MSAA depth is not supported by the host", uint32_t(samples));
      return nullptr;
    }
    created = CreateTrackedImage(
        device_, depth_format_, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, width,
        height, samples,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        nullptr, 0, rt->image, rscale);
  } else {
    if (!(props.framebufferColorSampleCounts & samples)) {
      MANTRA_WARN_ONCE("{}x MSAA color is not supported by the host", uint32_t(samples));
      return nullptr;
    }
    const bool is_64 = key.cls == RtClass::kColor64;
    const VkFormat* formats = is_64 ? kColor64Formats : kColor32Formats;
    const uint32_t format_count = is_64 ? uint32_t(std::size(kColor64Formats))
                                        : uint32_t(std::size(kColor32Formats));
    created = CreateTrackedImage(device_, formats[0], VK_IMAGE_ASPECT_COLOR_BIT, width, height,
                                 samples,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 formats, format_count, rt->image, rscale);
  }
  if (!created) {
    MANTRA_ERROR("failed to create a {}x{} {}x render target (base {} pitch {})", width, height,
                 uint32_t(samples), key.base_tiles, key.pitch_px);
    return nullptr;
  }
  MANTRA_DEBUG("render target: base {} pitch {} msaa {} {} -> {}x{}", key.base_tiles,
               key.pitch_px, 1u << uint32_t(key.msaa),
               key.cls == RtClass::kDepth ? "depth" : key.cls == RtClass::kColor64 ? "color64"
                                                                                    : "color32",
               width, height);

  // Start from zero rather than garbage.
  VkClearValue zero = {};
  VkRect2D whole = {{0, 0}, {width, height}};
  RenderTarget* result = rt.get();
  (twin ? depth_twins_ : work ? work_twins_ : targets_).emplace(key.Hash(), std::move(rt));
  GpuStep step(key.cls == RtClass::kDepth ? "creating and clearing a depth render target"
                                         : "creating and clearing a color render target");
  ClearAttachment(cmd, *result, GetView(*result, result->image.format), whole, zero);
  return result;
}

VkImageView RenderTargetPool::GetView(RenderTarget& rt, VkFormat format) {
  if (auto it = rt.views.find(format); it != rt.views.end()) {
    return it->second;
  }
  VkImageView view = CreateImageView(device_, rt.image.image, format, rt.image.aspect);
  if (!view) {
    MANTRA_ERROR("failed to create a render target view of format {}", int32_t(format));
  }
  rt.views.emplace(format, view);
  return view;
}

VkImageView RenderTargetPool::GetDepthSampleView(RenderTarget& rt) {
  // Keyed as UNDEFINED in `views` (no other view uses it).
  if (auto it = rt.views.find(VK_FORMAT_UNDEFINED); it != rt.views.end()) {
    return it->second;
  }
  VkImageView view =
      CreateImageView(device_, rt.image.image, depth_format_, VK_IMAGE_ASPECT_DEPTH_BIT);
  if (!view) {
    MANTRA_ERROR("failed to create a depth sampling view");
  }
  rt.views.emplace(VK_FORMAT_UNDEFINED, view);
  return view;
}

void RenderTargetPool::ClearAttachment(VkCommandBuffer cmd, RenderTarget& rt, VkImageView view,
                                       const VkRect2D& rect, const VkClearValue& value,
                                       VkImageAspectFlags aspects, bool defer) {
  if (!view) {
    return;
  }
  // Clamp to the image.
  VkRect2D clamped = rect;
  clamped.offset.x = std::clamp<int32_t>(rect.offset.x, 0, int32_t(rt.image.width));
  clamped.offset.y = std::clamp<int32_t>(rect.offset.y, 0, int32_t(rt.image.height));
  clamped.extent.width =
      std::min<uint32_t>(rect.extent.width, rt.image.width - uint32_t(clamped.offset.x));
  clamped.extent.height =
      std::min<uint32_t>(rect.extent.height, rt.image.height - uint32_t(clamped.offset.y));
  if (!clamped.extent.width || !clamped.extent.height) {
    return;
  }
  rt.NoteWritten(uint32_t(clamped.offset.y) + clamped.extent.height);
  // The image is RenderScaleUnits() larger than the guest surface.
  clamped = HostRect(clamped, rt.image.rscale);
  if (!clamped.extent.width || !clamped.extent.height) {
    return;
  }
  const bool is_depth = rt.key.cls == RtClass::kDepth;
  if (!aspects) {
    aspects = is_depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                       : VK_IMAGE_ASPECT_COLOR_BIT;
  }
  if (defer) {
    // A clear covering an earlier one (all of its aspects) supersedes it.
    auto covers = [&](const VkRect2D& r) {
      return r.offset.x >= clamped.offset.x && r.offset.y >= clamped.offset.y &&
             r.offset.x + int64_t(r.extent.width) <= clamped.offset.x + int64_t(clamped.extent.width) &&
             r.offset.y + int64_t(r.extent.height) <=
                 clamped.offset.y + int64_t(clamped.extent.height);
    };
    std::erase_if(rt.pending_clears, [&](const RenderTarget::PendingClear& p) {
      return (p.aspects & ~aspects) == 0 && covers(p.rect);
    });
    rt.pending_clears.push_back({view, clamped, value, aspects});
    ++deferred_clears_;
    if (rt.pending_clears.size() > 32 && !inside_rendering_) {
      FlushClears(cmd, rt);
    }
    return;
  }
  FlushClears(cmd, rt);
  rt.pending_clears.push_back({view, clamped, value, aspects});
  FlushClears(cmd, rt);
}

void RenderTargetPool::FlushClearsOutside(VkCommandBuffer cmd, RenderTarget& rt,
                                          const VkRect2D& area) {
  const int64_t ax0 = area.offset.x, ay0 = area.offset.y;
  const int64_t ax1 = ax0 + area.extent.width, ay1 = ay0 + area.extent.height;
  bool any_outside = false;
  for (const RenderTarget::PendingClear& p : rt.pending_clears) {
    const int64_t x0 = p.rect.offset.x, y0 = p.rect.offset.y;
    const int64_t x1 = x0 + p.rect.extent.width, y1 = y0 + p.rect.extent.height;
    if (x0 >= ax1 || x1 <= ax0 || y0 >= ay1 || y1 <= ay0) {
      any_outside = true;
    } else if (x0 < ax0 || y0 < ay0 || x1 > ax1 || y1 > ay1) {
      return;  // straddles the area: kept in order with the rest (all flushed)
    }
  }
  if (!any_outside) return;
  // Those outside touch no pixel of the ones inside: their order is free.
  std::vector<RenderTarget::PendingClear> inside;
  std::erase_if(rt.pending_clears, [&](const RenderTarget::PendingClear& p) {
    const int64_t x0 = p.rect.offset.x, y0 = p.rect.offset.y;
    const bool out = x0 >= ax1 || x0 + p.rect.extent.width <= ax0 || y0 >= ay1 ||
                     y0 + p.rect.extent.height <= ay0;
    if (!out) inside.push_back(p);
    return !out;
  });
  FlushClears(cmd, rt);
  rt.pending_clears = std::move(inside);
}

void RenderTargetPool::FlushClears(VkCommandBuffer cmd, RenderTarget& rt) {
  if (rt.pending_clears.empty() || !cmd) {
    return;
  }
  const auto& dfn = device_->functions();
  const bool is_depth = rt.key.cls == RtClass::kDepth;
  GpuStep step(is_depth ? "clearing a depth render target" : "clearing a color render target");
  if (is_depth) {
    TransitionImage(device_, cmd, rt.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                    kDepthAttachmentStage, kDepthAttachmentAccess);
  } else {
    TransitionImage(device_, cmd, rt.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    kColorAttachmentStage, kColorAttachmentAccess);
  }
  // One rendering instance per run of clears through the same view.
  for (size_t begin = 0; begin < rt.pending_clears.size();) {
    const VkImageView view = rt.pending_clears[begin].view;
    size_t end = begin;
    int64_t x0 = INT64_MAX, y0 = INT64_MAX, x1 = INT64_MIN, y1 = INT64_MIN;
    while (end < rt.pending_clears.size() && rt.pending_clears[end].view == view) {
      const VkRect2D& r = rt.pending_clears[end].rect;
      x0 = std::min<int64_t>(x0, r.offset.x);
      y0 = std::min<int64_t>(y0, r.offset.y);
      x1 = std::max<int64_t>(x1, r.offset.x + int64_t(r.extent.width));
      y1 = std::max<int64_t>(y1, r.offset.y + int64_t(r.extent.height));
      ++end;
    }
    // The view's format (render passes need it): views are kept by format.
    VkFormat format = is_depth ? depth_format_ : VK_FORMAT_UNDEFINED;
    for (const auto& [view_format, v] : rt.views) {
      if (v == view && view_format != VK_FORMAT_UNDEFINED) format = view_format;
    }
    PassBegin pass;
    pass.formats.samples = rt.image.samples;
    if (is_depth) {
      pass.formats.depth_stencil = format;
      pass.depth_stencil = {view, rt.image.layout};
    } else {
      pass.formats.color_count = 1;
      pass.formats.color[0] = format;
      pass.color[0] = {view, rt.image.layout};
    }
    pass.extent = {rt.image.host_width, rt.image.host_height};
    pass.area = {{int32_t(x0), int32_t(y0)}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    // One clear: the pass's load op over exactly its rectangle (no read of
    // what it replaces); the aspects it leaves keep their contents.
    size_t first = begin;
    if (end - begin == 1) {
      const RenderTarget::PendingClear& p = rt.pending_clears[begin];
      PassAttachment& a = is_depth ? pass.depth_stencil : pass.color[0];
      a.clear = p.value;
      if (p.aspects & (VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT)) {
        a.load = VK_ATTACHMENT_LOAD_OP_CLEAR;
      }
      if (p.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) a.stencil_load = VK_ATTACHMENT_LOAD_OP_CLEAR;
      ++first;
      ++flushed_clears_;
      ++clears_as_load_;
    }
    rendering_->Begin(cmd, pass);
    for (size_t i = first; i < end; ++i) {
      const RenderTarget::PendingClear& p = rt.pending_clears[i];
      VkClearAttachment clear = {};
      clear.aspectMask = p.aspects;
      clear.colorAttachment = 0;
      clear.clearValue = p.value;
      VkClearRect clear_rect = {};
      clear_rect.rect = p.rect;
      clear_rect.layerCount = 1;
      dfn.vkCmdClearAttachments(cmd, 1, &clear, 1, &clear_rect);
      ++flushed_clears_;
    }
    rendering_->End(cmd);
    begin = end;
  }
  rt.pending_clears.clear();
}

bool RenderTargetPool::TakeClearsForPass(RenderTarget& rt, VkImageView view, const VkRect2D& area,
                                         PassAttachment& attachment,
                                         std::vector<RenderTarget::PendingClear>& in_pass) {
  if (rt.pending_clears.empty()) return true;
  auto inside = [&](const VkRect2D& r) {
    return r.offset.x >= area.offset.x && r.offset.y >= area.offset.y &&
           r.offset.x + int64_t(r.extent.width) <= area.offset.x + int64_t(area.extent.width) &&
           r.offset.y + int64_t(r.extent.height) <= area.offset.y + int64_t(area.extent.height);
  };
  for (const RenderTarget::PendingClear& p : rt.pending_clears) {
    if (p.view != view || !inside(p.rect)) return false;
  }
  const RenderTarget::PendingClear& first = rt.pending_clears.front();
  const bool covers = first.rect.offset.x <= area.offset.x && first.rect.offset.y <= area.offset.y &&
                      first.rect.offset.x + int64_t(first.rect.extent.width) >=
                          area.offset.x + int64_t(area.extent.width) &&
                      first.rect.offset.y + int64_t(first.rect.extent.height) >=
                          area.offset.y + int64_t(area.extent.height);
  size_t from = 0;
  if (covers) {
    attachment.clear = first.value;
    if (first.aspects & (VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT)) {
      attachment.load = VK_ATTACHMENT_LOAD_OP_CLEAR;
    }
    if (first.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
      attachment.stencil_load = VK_ATTACHMENT_LOAD_OP_CLEAR;
    }
    from = 1;
    ++clears_as_load_;
  }
  in_pass.insert(in_pass.end(), rt.pending_clears.begin() + from, rt.pending_clears.end());
  flushed_clears_ += rt.pending_clears.size();
  rt.pending_clears.clear();
  return true;
}

void RenderTargetPool::ClearColor(VkCommandBuffer cmd, RenderTarget& rt,
                                  xenos::ColorRenderTargetFormat format, const VkRect2D& rect,
                                  uint64_t clear_value, bool defer) {
  using F = xenos::ColorRenderTargetFormat;
  VkClearValue value = {};
  float* c = value.color.float32;
  switch (format) {
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_GAMMA:
      for (uint32_t j = 0; j < 4; ++j) c[j] = float((clear_value >> (j * 8)) & 0xFF) / 255.0f;
      break;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_10_10_10_10:
      for (uint32_t j = 0; j < 3; ++j) c[j] = float((clear_value >> (j * 10)) & 0x3FF) / 1023.0f;
      c[3] = float((clear_value >> 30) & 0x3) / 3.0f;
      break;
    case F::k_2_10_10_10_FLOAT:
    case F::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      for (uint32_t j = 0; j < 3; ++j) {
        c[j] = xenos::Float7e3To32(uint32_t(clear_value >> (j * 10)) & 0x3FF);
      }
      c[3] = float((clear_value >> 30) & 0x3) / 3.0f;
      break;
    case F::k_16_16:
    case F::k_16_16_16_16:
      for (uint32_t j = 0; j < (format == F::k_16_16 ? 2u : 4u); ++j) {
        c[j] = Fixed16ToSnorm(uint16_t(clear_value >> (j * 16)));
      }
      break;
    case F::k_16_16_FLOAT:
    case F::k_16_16_16_16_FLOAT:
      for (uint32_t j = 0; j < (format == F::k_16_16_FLOAT ? 2u : 4u); ++j) {
        c[j] = rex::xenos_half_to_float(uint16_t(clear_value >> (j * 16)));
      }
      break;
    case F::k_32_FLOAT:
    case F::k_32_32_FLOAT: {
      uint32_t bits[2] = {uint32_t(clear_value), uint32_t(clear_value >> 32)};
      std::memcpy(c, bits, sizeof(bits));
    } break;
  }
  ClearAttachment(cmd, rt, GetView(rt, HostColorFormat(format)), rect, value, 0, defer);
}

void RenderTargetPool::ClearColorFloat(VkCommandBuffer cmd, RenderTarget& rt,
                                       xenos::ColorRenderTargetFormat format, const VkRect2D& rect,
                                       const float color[4], bool defer) {
  VkClearValue value = {};
  std::memcpy(value.color.float32, color, sizeof(value.color.float32));
  ClearAttachment(cmd, rt, GetView(rt, HostColorFormat(format)), rect, value, 0, defer);
}

void RenderTargetPool::ClearDepthStencil(VkCommandBuffer cmd, RenderTarget& rt,
                                         const VkRect2D& rect, bool clear_depth, float depth,
                                         bool clear_stencil, uint32_t stencil, bool defer) {
  VkClearValue value = {};
  value.depthStencil.depth = depth;
  value.depthStencil.stencil = stencil & 0xFF;
  const VkImageAspectFlags aspects = (clear_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                     (clear_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
  if (aspects) {
    ClearAttachment(cmd, rt, GetView(rt, depth_format_), rect, value, aspects, defer);
  }
}

void RenderTargetPool::ClearDepth(VkCommandBuffer cmd, RenderTarget& rt,
                                  xenos::DepthRenderTargetFormat format, const VkRect2D& rect,
                                  uint32_t clear_value) {
  VkClearValue value = {};
  const uint32_t depth24 = (clear_value >> 8) & 0xFFFFFF;
  value.depthStencil.depth = format == xenos::DepthRenderTargetFormat::kD24FS8
                                 ? xenos::Float20e4To32(depth24) * 0.5f
                                 : xenos::UNorm24To32(depth24);
  value.depthStencil.stencil = clear_value & 0xFF;
  ClearAttachment(cmd, rt, GetView(rt, depth_format_), rect, value);
}

// --- ResolvedSurfaces --------------------------------------------------------

VkFormat ResolvedSurfaces::HostFormat(xenos::ColorFormat format) {
  using F = xenos::ColorFormat;
  switch (format) {
    case F::k_8: return VK_FORMAT_R8_UNORM;
    case F::k_8_8: return VK_FORMAT_R8G8_UNORM;
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_A:
    case F::k_8_8_8_8_AS_16_16_16_16: return VK_FORMAT_R8G8B8A8_UNORM;
    case F::k_2_10_10_10:
    case F::k_2_10_10_10_AS_16_16_16_16: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case F::k_16: return VK_FORMAT_R16_UNORM;
    // Signed: resolves from the 16-bit fixed-point targets keep their bits
    // (textures reinterpret them with their own signedness).
    case F::k_16_16:
      return RenderTargetPool::Fixed16AsFloat() ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16_SNORM;
    case F::k_16_16_16_16:
      return RenderTargetPool::Fixed16AsFloat() ? VK_FORMAT_R16G16B16A16_SFLOAT
                                                : VK_FORMAT_R16G16B16A16_SNORM;
    case F::k_16_FLOAT: return VK_FORMAT_R16_SFLOAT;
    case F::k_16_16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case F::k_16_16_16_16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case F::k_32_32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case F::k_32_32_32_32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
  }
}

void ResolvedSurfaces::Destroy(ResolvedSurface& surface) {
  if (surface.view) {
    device_->functions().vkDestroyImageView(device_->device(), surface.view, nullptr);
    surface.view = VK_NULL_HANDLE;
  }
  for (auto& [swizzle, view] : surface.sample_views) {
    device_->functions().vkDestroyImageView(device_->device(), view, nullptr);
  }
  surface.sample_views.clear();
  DestroyTrackedImage(device_, surface.image);
}

void ResolvedSurfaces::Shutdown() {
  if (!device_) {
    return;
  }
  for (auto& [address, surface] : surfaces_) Destroy(*surface);
  for (auto& [frame, surface] : retired_) Destroy(*surface);
  surfaces_.clear();
  retired_.clear();
  device_ = nullptr;
}

void ResolvedSurfaces::Collect(uint64_t completed_frame) {
  std::erase_if(retired_, [&](auto& entry) {
    if (entry.first > completed_frame) {
      return false;
    }
    Destroy(*entry.second);
    return true;
  });
}

void ResolvedSurfaces::Initialize(const rex::ui::vulkan::VulkanDevice* device) {
  device_ = device;
  cmd_copy_image_ = reinterpret_cast<PFN_vkCmdCopyImage>(
      device->vulkan_instance()->functions().vkGetDeviceProcAddr(device->device(),
                                                                 "vkCmdCopyImage"));
}

void ResolvedSurfaces::PrepareWrite(VkCommandBuffer cmd, ResolvedSurface& surface) {
  if (!cmd) {
    return;
  }
  if (!surface.initialized) {
    surface.initialized = true;
    TransitionImage(device_, cmd, surface.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    /*discard=*/true);
    const VkClearColorValue zero = {};
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    device_->functions().vkCmdClearColorImage(cmd, surface.image.image,
                                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1,
                                              &range);
  }
  ResolvedSurface* old = surface.grown_from;
  surface.grown_from = nullptr;
  if (!old || !cmd_copy_image_ || !old->write_count) {
    return;
  }
  TransitionImage(device_, cmd, old->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  TransitionImage(device_, cmd, surface.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
  VkImageCopy region = {};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {std::min(old->image.host_width, surface.image.host_width),
                   std::min(old->image.host_height, surface.image.host_height), 1};
  cmd_copy_image_(cmd, old->image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  surface.image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  surface.write_count = old->write_count;
  surface.last_write_frame = old->last_write_frame;
}

ResolvedSurface* ResolvedSurfaces::Find(uint32_t address) {
  auto it = surfaces_.find(address);
  return it != surfaces_.end() ? it->second.get() : nullptr;
}

ResolvedSurface* ResolvedSurfaces::Get(uint32_t address, uint32_t pitch, uint32_t height,
                                       xenos::ColorFormat format, uint64_t frame, bool depth,
                                       uint32_t rscale) {
  const VkFormat host_format = depth ? VK_FORMAT_R32_SFLOAT : HostFormat(format);
  if (host_format == VK_FORMAT_UNDEFINED) {
    return nullptr;
  }
  const uint32_t max_dim = device_->properties().maxImageDimension2D;
  pitch = std::clamp<uint32_t>(pitch, 1, max_dim);
  height = std::clamp<uint32_t>(height, 1, max_dim);
  ResolvedSurface* grown_from = nullptr;
  if (auto it = surfaces_.find(address); it != surfaces_.end()) {
    ResolvedSurface& existing = *it->second;
    if (existing.format == format && existing.depth == depth && existing.image.width >= pitch &&
        existing.image.height >= height && existing.image.rscale == rscale) {
      existing.pitch = pitch;
      existing.height = height;
      return &existing;
    }
    // Different format or too small: replace; the old image may still be in
    // use by in-flight submissions.
    pitch = std::max(pitch, existing.image.width);
    height = std::max(height, existing.image.height);
    const bool grows = existing.format == format && existing.depth == depth &&
                       existing.image.rscale == rscale;
    retired_.emplace_back(frame, std::move(it->second));
    surfaces_.erase(it);
    if (grows) {
      grown_from = retired_.back().second.get();
    }
  }

  auto surface = std::make_unique<ResolvedSurface>();
  surface->grown_from = grown_from;
  surface->address = address;
  surface->pitch = pitch;
  surface->height = height;
  surface->format = format;
  surface->depth = depth;
  // RGBA8 resolves are often sampled as gamma (sRGB) textures.
  static const VkFormat srgb_pair[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
  surface->srgb_views = host_format == VK_FORMAT_R8G8B8A8_UNORM;
  if (!CreateTrackedImage(device_, host_format, VK_IMAGE_ASPECT_COLOR_BIT, pitch, height,
                          VK_SAMPLE_COUNT_1_BIT,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          surface->srgb_views ? srgb_pair : nullptr,
                          surface->srgb_views ? 2u : 0u, surface->image, rscale)) {
    MANTRA_ERROR("failed to create a {}x{} resolved surface (format {})", pitch, height,
                 uint32_t(format));
    return nullptr;
  }
  surface->view = CreateImageView(device_, surface->image.image, host_format,
                                  VK_IMAGE_ASPECT_COLOR_BIT);
  if (!surface->view) {
    Destroy(*surface);
    return nullptr;
  }
  MANTRA_DEBUG("resolved surface 0x{:08X}: {}x{} format {}", address, pitch, height,
               uint32_t(format));
  ResolvedSurface* result = surface.get();
  surfaces_.emplace(address, std::move(surface));
  return result;
}

}  // namespace mantra
