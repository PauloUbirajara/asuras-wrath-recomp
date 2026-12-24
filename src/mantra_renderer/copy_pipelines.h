#pragma once
// Texel-copy pipelines (shaders/copy.frag) used for EDRAM resolves and for
// presenting a resolved frontbuffer. One graphics pipeline per destination
// format and source sample mode, rendered through the RenderingBackend.
#include <cstdint>
#include <unordered_map>

#include <rex/ui/vulkan/api.h>

#include "rendering_backend.h"
#include "vk_image.h"

namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace mantra {

struct CopyPushConstants {
  // Source pixels added to the destination position (whole pixels, except
  // RecordHost's placed copies).
  float src_offset[2] = {0.0f, 0.0f};
  uint32_t sample_mask = 1;
  float scale = 1.0f;
  // Per output component: 0-3 = source component, 4 = 0.0, 5 = 1.0.
  uint32_t swizzle[4] = {0, 1, 2, 3};
  // 0 = copy, 1 = float -> 7e3 bits (10:10:10:2 unorm), 2 = the reverse,
  // 3 = copy with blurred sides (band below; what was drawn out there is
  // kept, unless sample_mask is 0).
  uint32_t mode = 0;
  // Source pixels per destination pixel, horizontally (render scales
  // differ; src_ratio_y below), and whether to filter bilinearly (else the
  // nearest texel).
  float src_ratio = 1.0f;
  uint32_t linear = 0;
  // mode 3 (present): outside this source rectangle (x0, y0, x1, y1: the
  // 16:9 picture of a widescreen menu or movie), a blurred, darkened copy of
  // it sampled at centre + (p - centre) *
  // band_scale.
  float band[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  float band_scale = 1.0f;
  float src_ratio_y = 1.0f;
};
static_assert(sizeof(CopyPushConstants) == 68);

struct CopyRect {
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;
};

class CopyPipelines {
 public:
  bool Initialize(const rex::ui::vulkan::VulkanDevice* device, RenderingBackend* rendering);
  void Shutdown();

  VkDescriptorSetLayout descriptor_set_layout() const { return set_layout_; }

  // Records dst[rect] = copy(src) into `cmd`. The caller transitions src to
  // SHADER_READ_ONLY_OPTIMAL and dst to COLOR_ATTACHMENT_OPTIMAL first.
  // `descriptor_pool` must be reset only after `cmd` completes. `rect`,
  // `dst_width`/`dst_height` and `constants.src_offset` are in guest pixels;
  // the destination is `rscale` / kScaleOne larger (RenderScaleUnits()), the source
  // `src_rscale` / kScaleOne (0: the same). Between different scales, `linear`
  // filters bilinearly (single-sampled sources only), else nearest.
  // `blur_view` (mode 3, single-sampled, the source's size and scale): what
  // the sides blur instead of the source (the picture before its HUD).
  bool Record(VkCommandBuffer cmd, VkDescriptorPool descriptor_pool, VkImageView src_view,
              bool src_multisampled, VkImageView dst_view, VkFormat dst_format,
              uint32_t dst_width, uint32_t dst_height, const CopyRect& rect,
              const CopyPushConstants& constants, Scale rscale = RenderScaleUnits(),
              Scale src_rscale = Scale{0, 0}, bool linear = false,
              VkImageView blur_view = VK_NULL_HANDLE);
  // As Record, everything in host pixels: `constants` as the shader takes
  // them (src_ratio, src_ratio_y, src_offset). `clear_outside`: the rest of
  // the destination is cleared to black in the same pass.
  bool RecordHost(VkCommandBuffer cmd, VkDescriptorPool descriptor_pool, VkImageView src_view,
                  bool src_multisampled, VkImageView dst_view, VkFormat dst_format,
                  uint32_t dst_width, uint32_t dst_height, const CopyRect& rect,
                  const CopyPushConstants& constants, VkImageView blur_view = VK_NULL_HANDLE,
                  bool clear_outside = false);

 private:
  VkPipeline GetPipeline(VkFormat dst_format, bool src_multisampled);

  const rex::ui::vulkan::VulkanDevice* device_ = nullptr;
  RenderingBackend* rendering_ = nullptr;
  VkShaderModule vs_ = VK_NULL_HANDLE;
  VkShaderModule fs_ = VK_NULL_HANDLE;
  VkShaderModule fs_ms_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
  std::unordered_map<uint64_t, VkPipeline> pipelines_;
};

}  // namespace mantra
