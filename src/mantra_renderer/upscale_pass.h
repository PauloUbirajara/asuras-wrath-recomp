#pragma once
// Upscaler: below 100% render scale, the game's last full-resolution draws
// (the post-process into the native presentation target, Sharp HUD) sample
// the lower-resolution scene through their own bilinear sampler. With a
// filter chosen (mantra_set_upscaler, render_scale.h), the picture is first
// enlarged to the game's resolution by that filter, and the draw samples the
// result instead (guest_draw.cpp PrepareTextures). Cached per source picture
// and resolve, so a picture sampled by several draws is enlarged once.
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <rex/ui/vulkan/api.h>

#include "rendering_backend.h"
#include "vk_image.h"

namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace mantra {

// mantra_set_upscaler's modes (launcher.cfg upscaler= names in launcher.cpp).
enum class Upscaler : uint32_t {
  kBilinear = 0,  // the game's own sampling: no pass
  kNearest = 1,
  kSharpBilinear = 2,
  kBicubic = 3,
  kLanczos = 4,
  kFsr1 = 5,
  kSgsr = 6,
  kCount
};
Upscaler CurrentUpscaler();
// 0 = off, 1 = most (RCAS after FSR 1's upscale; FSR 1 only).
float CurrentSharpness();

class UpscalePass {
 public:
  bool Initialize(const rex::ui::vulkan::VulkanDevice* device, RenderingBackend* rendering);
  void Shutdown();

  // What the pass needs from the command processor.
  struct Host {
    // `count` descriptor sets from one pool (null: none left).
    virtual VkDescriptorPool ReserveDescriptorSets(uint32_t count) = 0;
    // The current command buffer, outside any pass.
    virtual VkCommandBuffer BeginTransferCommands() = 0;
    virtual uint64_t CurrentSubmission() const = 0;

   protected:
    ~Host() = default;
  };

  struct Source {
    VkImageView view = VK_NULL_HANDLE;  // SHADER_READ_ONLY_OPTIMAL, swizzle applied
    VkImage image = VK_NULL_HANDLE;
    uint64_t writes = 0;  // changes when the picture is written
    VkFormat format = VK_FORMAT_UNDEFINED;  // the view's
    uint32_t width = 0, height = 0;          // the source image, host pixels
    uint32_t out_width = 0, out_height = 0;  // the game's resolution (guest texels)
  };

  // The enlarged picture's view (SHADER_READ_ONLY_OPTIMAL, the guest size),
  // or null: no filter chosen, or not possible here (the caller samples the
  // source as before).
  VkImageView Get(const Source& source, Host& host);

  // Once per frame: frees pictures no longer sampled once the GPU is done.
  void Trim(uint64_t completed_submission, uint64_t current_submission);

 private:
  enum Variant : uint32_t { kClassic = 0, kEasu, kSgsrVariant, kRcas, kVariantCount };
  struct Entry {
    TrackedImage out, mid;  // mid: the filter's output before RCAS
    VkImageView out_view = VK_NULL_HANDLE, mid_view = VK_NULL_HANDLE;
    VkImage source = VK_NULL_HANDLE;
    uint64_t writes = 0;
    Upscaler mode = Upscaler::kBilinear;
    float sharpness = -1.0f;
    uint64_t last_used = 0;
  };
  struct Retired {
    TrackedImage images[2];
    VkImageView views[2] = {};
    uint64_t submission = 0;
  };

  bool FormatUsable(VkFormat format);
  VkPipeline GetPipeline(VkFormat format, Variant variant);
  bool Draw(VkCommandBuffer cmd, VkDescriptorPool pool, Variant variant, VkImageView src,
            uint32_t src_width, uint32_t src_height, TrackedImage& dst, VkImageView dst_view,
            Upscaler mode, float sharpness);
  void Retire(Entry& entry, uint64_t submission);

  const rex::ui::vulkan::VulkanDevice* device_ = nullptr;
  RenderingBackend* rendering_ = nullptr;
  VkShaderModule vs_ = VK_NULL_HANDLE;
  VkShaderModule fs_[kVariantCount] = {};
  VkSampler sampler_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
  std::unordered_map<uint64_t, VkPipeline> pipelines_;
  std::unordered_map<VkFormat, bool> formats_;
  std::unordered_map<VkImageView, Entry> entries_;
  std::vector<Retired> retired_;
};

}  // namespace mantra
