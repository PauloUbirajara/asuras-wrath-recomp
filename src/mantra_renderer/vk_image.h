#pragma once
// Small Vulkan helpers shared by the mantra render-target pool, the resolved
// surface registry and the copy pipelines: images that remember their current
// layout/stage/access so barriers can be emitted on demand.
#include <cstdint>

#include <rex/ui/vulkan/api.h>

namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace mantra {

// Host pixels per guest pixel on each axis, in kScaleOne units (kScaleOne =
// the game's own resolution). Render resolution width % and height % are
// independent (launcher render_scale_x / render_scale_y). 11520 is the least
// common multiple of 1280 and 720: every whole width and height of the
// 1280x720 frame is a whole number of units (3392 x 2400: 30528 x 38400), so
// a size typed in pixels renders at exactly that size.
inline constexpr uint32_t kScaleOne = 11520;
struct Scale {
  uint32_t x = kScaleOne;
  uint32_t y = kScaleOne;
  constexpr Scale() = default;
  constexpr Scale(uint32_t sx, uint32_t sy) : x(sx), y(sy) {}
  constexpr bool operator==(const Scale&) const = default;
  constexpr bool Native() const { return x == kScaleOne && y == kScaleOne; }
  // Smaller than the game's resolution on either axis (the presentation
  // target then stays native: Sharp HUD).
  constexpr bool Below() const { return x < kScaleOne || y < kScaleOne; }
  constexpr bool Uniform() const { return x == y; }
  double FactorX() const { return double(x) / kScaleOne; }
  double FactorY() const { return double(y) / kScaleOne; }
};
inline constexpr Scale kNativeScale{};

struct TrackedImage {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
  // In guest pixels. Render targets, resolved surfaces and textures copied
  // from them are allocated `rscale` / kScaleOne times larger (RenderScaleUnits()), so
  // host_width/host_height are the real image size; rects given to Vulkan go
  // through HostRect().
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t host_width = 0;
  uint32_t host_height = 0;
  Scale rscale;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;

  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  VkAccessFlags access = 0;
};

// MANTRA_NO_COMPRESSION=1 (Android: Enhancements › No image compression):
// mutable-format images ask the driver not to compress them.
bool NoCompression();

// Creates a 2D, single-mip, single-layer image with dedicated device-local
// memory. `view_formats` (optional) makes the image mutable-format.
bool CreateTrackedImage(const rex::ui::vulkan::VulkanDevice* device, VkFormat format,
                        VkImageAspectFlags aspect, uint32_t width, uint32_t height,
                        VkSampleCountFlagBits samples, VkImageUsageFlags usage,
                        const VkFormat* view_formats, uint32_t view_format_count,
                        TrackedImage& out, Scale rscale = kNativeScale);
void DestroyTrackedImage(const rex::ui::vulkan::VulkanDevice* device, TrackedImage& image);

// Device memory mantra holds (all dedicated allocations), for the periodic
// memory line and the device-lost report. Note each allocation after it is
// made; free through FreeDeviceMemory.
void NoteDeviceMemory(VkDeviceMemory memory, VkDeviceSize size);
void NoteImageMemory(const rex::ui::vulkan::VulkanDevice* device, VkImage image,
                     VkDeviceMemory memory);
void FreeDeviceMemory(const rex::ui::vulkan::VulkanDevice* device, VkDeviceMemory memory);
struct DeviceMemoryTotals {
  uint64_t count = 0, bytes = 0;            // live
  uint64_t peak_count = 0, peak_bytes = 0;  // highest so far
  uint64_t allocated = 0, freed = 0;        // allocations made / freed so far
};
DeviceMemoryTotals DeviceMemoryInUse();

VkImageView CreateImageView(const rex::ui::vulkan::VulkanDevice* device, VkImage image,
                            VkFormat format, VkImageAspectFlags aspect);

// Emits a barrier moving the image to (layout, stage, access). `discard` lets
// the old contents go (transition from UNDEFINED).
void TransitionImage(const rex::ui::vulkan::VulkanDevice* device, VkCommandBuffer cmd,
                     TrackedImage& image, VkImageLayout layout, VkPipelineStageFlags stage,
                     VkAccessFlags access, bool discard = false);

// Internal resolution: host pixels per guest pixel, per axis, in kScaleOne
// units (kScaleOne = the game's 1280x720; 9 units a pixel across, 16 down). From
// MANTRA_RENDER_SCALE at start (a factor "1.5", a target height "1080", or
// "2x1" / "2560x720" for width x height), then mantra_set_render_scale_xy
// (render_scale.h); 5% to 4x each. A change takes effect at the
// next frame (ApplyPendingRenderScale, at swap): render targets are recreated
// at the new scale as they are next used.
constexpr uint32_t kMinScaleUnits = kScaleOne / 20, kMaxScaleUnits = kScaleOne * 4;
static_assert(kMaxScaleUnits <= 0xFFFF, "a scale's units are packed in 16 bits (vk_image.cpp Pack)");
Scale RenderScaleUnits();
// Unequal width and height scales need pixel shaders reading both
// (shader cache v12+); with an older cache the height scale follows the width.
void SetAnisotropicScaleSupported(bool supported);
// Takes a pending mantra_set_render_scale; returns whether the scale changed.
bool ApplyPendingRenderScale();
// The scale last asked for (mantra_set_render_scale_xy or the environment).
Scale RequestedRenderScale();
// Integer scaling: the scale used in place of the requested one, so the
// frame fills the window by whole multiples (upscale_pass.h IntegerFitScale);
// Scale{0, 0}: none (the requested one again). From the next frame.
void SetFittedRenderScale(Scale fitted);
// An image at `rscale` couldn't be made (out of GPU memory: 400% on a 4 GB
// card): the render scale lowered by a quarter from the next frame, down to
// 1x, instead of a black picture.
void RenderScaleTooLarge(Scale rscale);
// Guest -> host pixels on one axis, `units` that axis's scale (coordinates
// floor, sizes cover the whole guest size).
inline uint32_t HostCoord(uint32_t guest, uint32_t units) {
  return uint32_t(uint64_t(guest) * units / kScaleOne);
}
inline uint32_t HostSize(uint32_t guest, uint32_t units) {
  return uint32_t((uint64_t(guest) * units + kScaleOne - 1) / kScaleOne);
}
// A non-empty guest rect stays at least 1 host pixel wide and high: at low
// scales (5%: 1/20) small rects would otherwise round to nothing, and a
// zero-sized render area is invalid (Mali may fault on it). x0 < the image's
// host size whenever the guest offset is inside the image, so x0 + 1 fits.
inline VkRect2D HostRect(const VkRect2D& guest, Scale rscale) {
  if (rscale.Native()) return guest;
  const uint32_t x0 = HostCoord(uint32_t(guest.offset.x), rscale.x);
  const uint32_t y0 = HostCoord(uint32_t(guest.offset.y), rscale.y);
  uint32_t x1 = HostCoord(uint32_t(guest.offset.x) + guest.extent.width, rscale.x);
  uint32_t y1 = HostCoord(uint32_t(guest.offset.y) + guest.extent.height, rscale.y);
  if (guest.extent.width && x1 <= x0) x1 = x0 + 1;
  if (guest.extent.height && y1 <= y0) y1 = y0 + 1;
  return {{int32_t(x0), int32_t(y0)}, {x1 - x0, y1 - y0}};
}

// Common attachment/sampling states.
inline constexpr VkPipelineStageFlags kColorAttachmentStage =
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
inline constexpr VkAccessFlags kColorAttachmentAccess =
    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
inline constexpr VkPipelineStageFlags kDepthAttachmentStage =
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
inline constexpr VkAccessFlags kDepthAttachmentAccess =
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

}  // namespace mantra
