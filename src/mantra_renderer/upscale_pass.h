#pragma once
// Upscaler: below 100% render scale, the game's last full-resolution draws
// (the post-process into the native presentation target, Sharp HUD) sample
// the lower-resolution scene through their own bilinear sampler. With a
// filter chosen (mantra_set_upscaler, render_scale.h), the picture is first
// enlarged to the game's resolution by that filter, and the draw samples the
// result instead (guest_draw.cpp PrepareTextures). Cached per source picture
// and resolve, so a picture sampled by several draws is enlarged once. The
// filters themselves are in upscalers/ (upscale_filter.h).
#include <cstdint>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/ui/vulkan/api.h>

#include "rendering_backend.h"
#include "vk_image.h"

namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace mantra {

class UpscaleFilter;  // upscalers/upscale_filter.h: one file per filter

// mantra_set_upscaler's modes (launcher.cfg upscaler= names in launcher.cpp).
enum class Upscaler : uint32_t {
  kBilinear = 0,  // the game's own sampling: no pass
  kNearest = 1,
  kSharpBilinear = 2,
  kBicubic = 3,
  kFsr1 = 4,
  kSgsr = 5,
  kNis = 6,  // NVIDIA Image Scaling (sharpens itself: CurrentSharpness)
  kCount
};
Upscaler CurrentUpscaler();
// 0 = off, 1 = most: RCAS after FSR 1's upscale, or NIS's own sharpening.
float CurrentSharpness();
// FXAA on the presented frame (mantra_set_fxaa).
bool FxaaEnabled();
// The size to enlarge a presented frame of `width` x `height` guest pixels
// (`host_width` x `host_height` real ones, at the render scale) to for the
// window (mantra_set_window_size), shown as the presentation mode shows it
// (fit, fill, stretched). False: the window isn't larger, or its size isn't
// known.
bool WindowTarget(uint32_t width, uint32_t height, uint32_t host_width, uint32_t host_height,
                  uint32_t& target_width, uint32_t& target_height);
// Integer scaling (mantra_set_integer_scaling): the presented frame enlarged
// by whole multiples only, centered in the window's picture, black around.
bool IntegerScaling();
struct IntegerPlacement {
  uint32_t width = 0, height = 0;           // the picture (the presenter shows it 1:1)
  uint32_t x = 0, y = 0;                    // where the frame goes in it
  uint32_t rect_width = 0, rect_height = 0;  // the frame enlarged
  uint32_t scale_x = 1, scale_y = 1;        // the multiples
};
// Integer scaling's render scale: the requested one moved to the nearest
// whose frame fills the window's picture by a whole multiple N (the render
// resolution = the picture / N, N from the requested: 50% in 1920x1080 ->
// 3x, 640x360), each axis's N apart when the requested width and height
// differ. False: integer scaling is off or the window's size is unknown.
bool IntegerFitScale(uint32_t width, uint32_t height, Scale requested, Scale& out,
                     uint32_t& multiple_x, uint32_t& multiple_y);
// False: integer scaling is off, the window's size is unknown, or the frame
// is larger than the window (then shown as usual).
bool IntegerTarget(uint32_t width, uint32_t height, uint32_t host_width, uint32_t host_height,
                   IntegerPlacement& out);
// The last presented frame's size in guest pixels (before the render scale),
// for mantra_frame_enlarges.
void NoteFrameSize(uint32_t width, uint32_t height);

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
    uint32_t out_width = 0, out_height = 0;  // the size wanted (scene: the game's resolution)
    // The game's scene before its post-process (whose bloom picks up
    // sharpening's overshoot), not a finished frame: NIS doesn't sharpen it.
    bool scene = false;
  };

  // The enlarged picture's view (SHADER_READ_ONLY_OPTIMAL, the guest size),
  // or null: no filter chosen, or not possible here (the caller samples the
  // source as before).
  VkImageView Get(const Source& source, Host& host);

  // The last enlarged picture made from `source_view` (null: none).
  TrackedImage* Output(VkImageView source_view) {
    auto it = entries_.find(source_view);
    return it != entries_.end() && it->second.out.image ? &it->second.out : nullptr;
  }

  // FXAA (when on): anti-aliases the frame about to be presented, in place
  // (any render scale; the HUD too). `writes` changes when the frame is
  // written: a frame presented again isn't smoothed twice.
  void ApplyFxaa(TrackedImage& frame, VkImageView view, uint64_t writes, Host& host);

  // Once per frame: frees pictures no longer sampled once the GPU is done.
  void Trim(uint64_t completed_submission, uint64_t current_submission);

 private:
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
  VkShaderModule GetModule(const UpscaleFilter& filter);
  VkPipeline GetPipeline(VkFormat format, const UpscaleFilter& filter);
  bool Draw(VkCommandBuffer cmd, VkDescriptorPool pool, const UpscaleFilter& filter,
            VkImageView src, uint32_t src_width, uint32_t src_height, TrackedImage& dst,
            VkImageView dst_view, float sharpness);
  void Retire(Entry& entry, uint64_t submission);

  const rex::ui::vulkan::VulkanDevice* device_ = nullptr;
  RenderingBackend* rendering_ = nullptr;
  VkShaderModule vs_ = VK_NULL_HANDLE;
  std::unordered_map<const UpscaleFilter*, VkShaderModule> modules_;
  VkSampler sampler_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
  std::map<std::pair<VkFormat, const UpscaleFilter*>, VkPipeline> pipelines_;
  std::unordered_map<VkFormat, bool> formats_;
  std::unordered_map<VkImageView, Entry> entries_;
  std::vector<Retired> retired_;
  // ApplyFxaa: the smoothed frame before it's copied back, and the frame
  // last smoothed.
  Entry fxaa_;
};

}  // namespace mantra
