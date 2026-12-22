#include "vk_image.h"
#include "render_scale.h"
#include "mantra_log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/util.h>

namespace mantra {

namespace vk = rex::ui::vulkan;

bool NoCompression() {
  static const bool on = [] {
    const char* env = std::getenv("MANTRA_NO_COMPRESSION");
    return env && *env && std::strcmp(env, "0") != 0;
  }();
  return on;
}

bool CreateTrackedImage(const vk::VulkanDevice* device, VkFormat format,
                        VkImageAspectFlags aspect, uint32_t width, uint32_t height,
                        VkSampleCountFlagBits samples, VkImageUsageFlags usage,
                        const VkFormat* view_formats, uint32_t view_format_count,
                        TrackedImage& out, Scale rscale) {
  const uint32_t guest_width = width, guest_height = height;
  width = HostSize(width, rscale.x);
  height = HostSize(height, rscale.y);
  VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  VkImageFormatListCreateInfo format_list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
  VkImageCompressionControlEXT compression = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT};
  if (view_format_count) {
    info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (device->extensions().ext_1_2_KHR_image_format_list) {
      format_list.viewFormatCount = view_format_count;
      format_list.pViewFormats = view_formats;
      format_list.pNext = info.pNext;
      info.pNext = &format_list;
    }
    // MANTRA_NO_COMPRESSION=1: ask the driver not to compress an image read
    // in several formats. Upstream Turnip already doesn't; some custom builds
    // seem to, which shows as coloured blocks.
    static const bool logged = [&] {
      if (NoCompression()) {
        MANTRA_INFO("No image compression: {}", device->properties().imageCompressionControl
                                                    ? "on" : "not supported by this driver");
      }
      return true;
    }();
    (void)logged;
    if (NoCompression() && device->properties().imageCompressionControl) {
      compression.flags = VK_IMAGE_COMPRESSION_DISABLED_EXT;
      compression.pNext = info.pNext;
      info.pNext = &compression;
    }
  }
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = samples;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  out = TrackedImage{};
  if (!vk::util::CreateDedicatedAllocationImage(device, info, vk::util::MemoryPurpose::kDeviceLocal,
                                                out.image, out.memory)) {
    RenderScaleTooLarge(rscale);
    return false;
  }
  NoteImageMemory(device, out.image, out.memory);
  out.format = format;
  out.aspect = aspect;
  out.width = guest_width;
  out.height = guest_height;
  out.host_width = width;
  out.host_height = height;
  out.rscale = rscale;
  out.samples = samples;
  return true;
}

namespace {
uint32_t ScaleUnitsFor(double factor) {
  if (!(factor > 0.0)) return kScaleOne;
  return uint32_t(std::clamp<long>(std::lround(factor * kScaleOne), kMinScaleUnits, kMaxScaleUnits));
}
// A Scale packed in one word (x in the low half, y in the high; 0 = none).
uint32_t Pack(Scale s) { return s.x | (s.y << 16); }
Scale Unpack(uint32_t v) { return {v & 0xFFFF, v >> 16}; }
// MANTRA_RENDER_SCALE: "1.5" (both axes), "1080" (a target height), "2x1"
// (width x height factors) or "2560x1440" (a target size).
Scale ScaleFromEnvironment() {
  const char* env = std::getenv("MANTRA_RENDER_SCALE");
  if (!env || !*env) return kNativeScale;
  char* end = nullptr;
  double x = std::strtod(env, &end);
  double y = x;
  if (end && (*end == 'x' || *end == 'X')) {
    y = std::strtod(end + 1, nullptr);
    if (x >= 100.0) x /= 1280.0;  // a target size
    if (y >= 100.0) y /= 720.0;
  } else if (x >= 100.0) {
    x = y = x / 720.0;  // a target height
  }
  return {ScaleUnitsFor(x), ScaleUnitsFor(y)};
}
// The scale in use (changed only on the GPU thread, at swap), the one
// mantra_set_render_scale_xy asked for (0: none pending), and whether the
// pixel shaders can take unequal axes.
const Scale g_env_scale = ScaleFromEnvironment();
std::atomic<uint32_t> g_scale_units{Pack(g_env_scale)};
std::atomic<uint32_t> g_pending_units{0};
std::atomic<bool> g_anisotropic{true};
// The scale asked for, last (mantra_set_render_scale_xy or the environment),
// before an old shader cache made it uniform.
std::atomic<uint32_t> g_requested{Pack(g_env_scale)};

Scale Usable(Scale s) {
  if (!g_anisotropic.load(std::memory_order_relaxed)) s.y = s.x;
  return s;
}
}  // namespace

Scale RenderScaleUnits() { return Unpack(g_scale_units.load(std::memory_order_relaxed)); }

void SetAnisotropicScaleSupported(bool supported) {
  g_anisotropic = supported;
  const Scale requested = Unpack(g_requested.load(std::memory_order_relaxed));
  if (!supported && !requested.Uniform()) {
    MANTRA_WARN("render resolution {}% x {}% needs a shader cache from version 12: using {}% x {}% "
                "until the shader cache is rebuilt",
                requested.x * 100 / kScaleOne, requested.y * 100 / kScaleOne,
                requested.x * 100 / kScaleOne, requested.x * 100 / kScaleOne);
  }
  g_scale_units = Pack(Usable(RenderScaleUnits()));
}

void RenderScaleTooLarge(Scale rscale) {
  const Scale current = RenderScaleUnits();
  // Only for the scale in use (not a native image, nor one of an old scale).
  if (uint64_t(rscale.x) * rscale.y <= uint64_t(kScaleOne) * kScaleOne || rscale != current) return;
  const Scale lower{std::max(std::min(kScaleOne, current.x), current.x * 3 / 4),
                    std::max(std::min(kScaleOne, current.y), current.y * 3 / 4)};
  uint32_t pending = g_pending_units.load(std::memory_order_relaxed);
  while (!pending ||
         uint64_t(Unpack(pending).x) * Unpack(pending).y > uint64_t(lower.x) * lower.y) {
    if (g_pending_units.compare_exchange_weak(pending, Pack(lower), std::memory_order_relaxed)) {
      MANTRA_WARN("render scale {}x{} doesn't fit in GPU memory: lowered to {}x{}",
                  current.FactorX(), current.FactorY(), lower.FactorX(), lower.FactorY());
      return;
    }
  }
}

namespace {
std::atomic<uint32_t> g_fitted{0};  // SetFittedRenderScale's (0: none)
}  // namespace

Scale RequestedRenderScale() { return Unpack(g_requested.load(std::memory_order_relaxed)); }

void SetFittedRenderScale(Scale fitted) {
  const uint32_t packed = fitted.x && fitted.y ? Pack(fitted) : 0;
  if (g_fitted.exchange(packed) == packed) return;
  g_pending_units = packed ? packed : g_requested.load(std::memory_order_relaxed);
}

bool ApplyPendingRenderScale() {
  const uint32_t pending = g_pending_units.exchange(0);
  if (!pending) return false;
  const uint32_t usable = Pack(Usable(Unpack(pending)));
  return g_scale_units.exchange(usable) != usable;
}

void DestroyTrackedImage(const vk::VulkanDevice* device, TrackedImage& image) {
  const auto& dfn = device->functions();
  if (image.image != VK_NULL_HANDLE) {
    dfn.vkDestroyImage(device->device(), image.image, nullptr);
  }
  FreeDeviceMemory(device, image.memory);
  image = TrackedImage{};
}

namespace {
std::mutex g_memory_mutex;
std::unordered_map<VkDeviceMemory, VkDeviceSize> g_memory;
DeviceMemoryTotals g_memory_totals;
}  // namespace

void NoteDeviceMemory(VkDeviceMemory memory, VkDeviceSize size) {
  if (memory == VK_NULL_HANDLE) return;
  std::lock_guard lock(g_memory_mutex);
  auto [it, inserted] = g_memory.try_emplace(memory, size);
  if (!inserted) return;
  DeviceMemoryTotals& t = g_memory_totals;
  ++t.count;
  ++t.allocated;
  t.bytes += size;
  t.peak_count = std::max(t.peak_count, t.count);
  t.peak_bytes = std::max(t.peak_bytes, t.bytes);
}

void NoteImageMemory(const vk::VulkanDevice* device, VkImage image, VkDeviceMemory memory) {
  if (image == VK_NULL_HANDLE || memory == VK_NULL_HANDLE) return;
  VkMemoryRequirements requirements = {};
  device->functions().vkGetImageMemoryRequirements(device->device(), image, &requirements);
  NoteDeviceMemory(memory, requirements.size);
}

void FreeDeviceMemory(const vk::VulkanDevice* device, VkDeviceMemory memory) {
  if (memory == VK_NULL_HANDLE) return;
  {
    std::lock_guard lock(g_memory_mutex);
    auto it = g_memory.find(memory);
    if (it != g_memory.end()) {
      DeviceMemoryTotals& t = g_memory_totals;
      --t.count;
      ++t.freed;
      t.bytes -= it->second;
      g_memory.erase(it);
    }
  }
  device->functions().vkFreeMemory(device->device(), memory, nullptr);
}

DeviceMemoryTotals DeviceMemoryInUse() {
  std::lock_guard lock(g_memory_mutex);
  return g_memory_totals;
}

VkImageView CreateImageView(const vk::VulkanDevice* device, VkImage image, VkFormat format,
                            VkImageAspectFlags aspect) {
  VkImageViewCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = image;
  info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  info.format = format;
  info.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                     VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
  info.subresourceRange = vk::util::InitializeSubresourceRange(aspect);
  VkImageView view = VK_NULL_HANDLE;
  if (device->functions().vkCreateImageView(device->device(), &info, nullptr, &view) !=
      VK_SUCCESS) {
    return VK_NULL_HANDLE;
  }
  return view;
}

void TransitionImage(const vk::VulkanDevice* device, VkCommandBuffer cmd, TrackedImage& image,
                     VkImageLayout layout, VkPipelineStageFlags stage, VkAccessFlags access,
                     bool discard) {
  const bool layout_changes = discard || image.layout != layout;
  // Read-after-read needs no barrier; anything involving a write does.
  constexpr VkAccessFlags kWriteMask =
      VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
      VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  if (!layout_changes && !(image.access & kWriteMask) && !(access & kWriteMask)) {
    image.stage |= stage;
    image.access |= access;
    return;
  }
  VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.srcAccessMask = discard ? 0 : image.access;
  barrier.dstAccessMask = access;
  barrier.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : image.layout;
  barrier.newLayout = layout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image.image;
  barrier.subresourceRange = vk::util::InitializeSubresourceRange(image.aspect);
  device->functions().vkCmdPipelineBarrier(cmd, image.stage, stage, 0, 0, nullptr, 0, nullptr, 1,
                                           &barrier);
  image.layout = layout;
  image.stage = stage;
  image.access = access;
}

}  // namespace mantra

void mantra_set_render_scale(double factor) { mantra_set_render_scale_xy(factor, factor); }

void mantra_set_render_scale_xy(double factor_x, double factor_y) {
  const mantra::Scale s{mantra::ScaleUnitsFor(factor_x), mantra::ScaleUnitsFor(factor_y)};
  mantra::g_requested = mantra::Pack(s);
  mantra::g_pending_units = mantra::Pack(s);
  mantra::g_fitted = 0;  // integer scaling fits the new one at the next frame
}
