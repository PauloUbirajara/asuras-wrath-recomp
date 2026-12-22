#include "upscale_pass.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/util.h>

#include "draw_pipelines.h"
#include "mantra_log.h"
#include "movie_frame.h"
#include "render_scale.h"

namespace mantra {

namespace {

const uint32_t kFullscreenVs[] = {
#include "fullscreen.vert.inc"
};
const uint32_t kUpscaleFs[] = {
#include "upscale.frag.inc"
};
const uint32_t kEasuFs[] = {
#include "upscale_easu.frag.inc"
};
const uint32_t kSgsrFs[] = {
#include "upscale_sgsr.frag.inc"
};
const uint32_t kRcasFs[] = {
#include "upscale_rcas.frag.inc"
};
const uint32_t kNisFs[] = {
#include "upscale_nis.frag.inc"
};
const uint32_t kFxaaFs[] = {
#include "upscale_fxaa.frag.inc"
};

// Matches upscale.frag's push constants.
struct UpscaleConstants {
  uint32_t con[4][4] = {};
  float src_size[2] = {};
  float dst_size[2] = {};
  uint32_t mode = 0;
  float sharpness = 0.0f;
  uint32_t pad[2] = {};
};
static_assert(sizeof(UpscaleConstants) == 96);

constexpr VkPipelineStageFlags kSampleStages =
    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
// Pictures not sampled for this many submissions are freed.
constexpr uint64_t kUnusedSubmissions = 240;

uint32_t Bits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

// MANTRA_UPSCALER: a mode number (Upscaler); MANTRA_SHARPNESS: 0-100.
std::atomic<uint32_t> g_mode{[] {
  const char* env = std::getenv("MANTRA_UPSCALER");
  const uint32_t mode = env ? uint32_t(std::atoi(env)) : 0;
  return mode < uint32_t(Upscaler::kCount) ? mode : 0;
}()};
std::atomic<float> g_sharpness{[] {
  const char* env = std::getenv("MANTRA_SHARPNESS");
  return env ? std::clamp(float(std::atof(env)) / 100.0f, 0.0f, 1.0f) : 0.0f;
}()};
std::atomic<bool> g_fxaa{[] {
  const char* env = std::getenv("MANTRA_FXAA");
  return env && *env && *env != '0';
}()};

}  // namespace

std::atomic<uint32_t> g_window_width{0}, g_window_height{0};
std::atomic<uint32_t> g_frame_width{0}, g_frame_height{0};

void NoteFrameSize(uint32_t width, uint32_t height) {
  g_frame_width.store(width, std::memory_order_relaxed);
  g_frame_height.store(height, std::memory_order_relaxed);
}

bool FxaaEnabled() { return g_fxaa.load(std::memory_order_relaxed); }

namespace {
// The window's picture for a frame of `width` x `height` guest pixels, as the
// presentation mode shows it (fit, fill, stretched); false: the window's size
// isn't known.
bool WindowPicture(uint32_t width, uint32_t height, uint32_t& target_width,
                   uint32_t& target_height) {
  const uint32_t ww = g_window_width.load(std::memory_order_relaxed);
  const uint32_t wh = g_window_height.load(std::memory_order_relaxed);
  if (!width || !height || !ww || !wh) {
    return false;
  }
  constexpr uint32_t kMax = 8192;
  const Aspect aspect = PresentAspect();
  if (aspect == Aspect::kStretch || aspect == Aspect::kWidescreen) {
    // Stretched over the whole window.
    target_width = std::min(ww, kMax);
    target_height = std::min(wh, kMax);
  } else {
    // Kept in shape (the guest frame's: the render resolution's width and
    // height may differ): fit inside the window, or fill it (cropped).
    const double sx = double(ww) / width, sy = double(wh) / height;
    const double s = aspect == Aspect::kFill ? std::max(sx, sy) : std::min(sx, sy);
    target_width = std::min(uint32_t(std::lround(width * s)), kMax);
    target_height = std::min(uint32_t(std::lround(height * s)), kMax);
  }
  return true;
}

std::atomic<bool> g_integer{[] {
  const char* env = std::getenv("MANTRA_INTEGER_SCALING");
  return env && *env && *env != '0';
}()};
}  // namespace

bool WindowTarget(uint32_t width, uint32_t height, uint32_t host_width, uint32_t host_height,
                  uint32_t& target_width, uint32_t& target_height) {
  if (!WindowPicture(width, height, target_width, target_height)) return false;
  // Only worth it when the window is clearly larger (never to shrink).
  return target_width >= host_width + host_width / 16 ||
         target_height >= host_height + host_height / 16;
}

bool IntegerScaling() { return g_integer.load(std::memory_order_relaxed); }

bool IntegerFitScale(uint32_t width, uint32_t height, Scale requested, Scale& out,
                     uint32_t& multiple_x, uint32_t& multiple_y) {
  uint32_t pw, ph;
  if (!IntegerScaling() || !WindowPicture(width, height, pw, ph)) return false;
  const auto multiple = [](uint32_t picture, uint32_t guest, double factor) {
    return uint32_t(std::max(1L, std::lround(picture / (guest * factor))));
  };
  // One N for both (from the height: the window's height is the game's 720
  // in widescreen too), square pixels; apart when asked apart.
  multiple_y = multiple(ph, height, requested.FactorY());
  multiple_x = requested.Uniform() ? multiple_y : multiple(pw, width, requested.FactorX());
  const auto units = [](uint32_t picture, uint32_t n, uint32_t guest) {
    return uint32_t(std::clamp<uint64_t>(uint64_t(picture / n) * kScaleOne / guest,
                                         kMinScaleUnits, kMaxScaleUnits));
  };
  out = Scale{units(pw, multiple_x, width), units(ph, multiple_y, height)};
  return true;
}

bool IntegerTarget(uint32_t width, uint32_t height, uint32_t host_width, uint32_t host_height,
                   IntegerPlacement& out) {
  if (!IntegerScaling() || !host_width || !host_height ||
      !WindowPicture(width, height, out.width, out.height)) {
    return false;
  }
  // Whole multiples per axis that fit the window's picture and keep its
  // shape: equal unless the render resolution's width and height differ
  // (50% x 25%: twice as many down as across). The largest pair whose shape
  // is within 2% of the picture's (render sizes are rounded to whole pixels).
  const double want = double(out.width) * host_height / (double(out.height) * host_width);
  out.scale_x = out.scale_y = 0;
  for (uint32_t kx = out.width / host_width; kx >= 1; --kx) {
    const double ideal_y = kx / want;
    const uint32_t ky = uint32_t(std::lround(ideal_y));
    if (ky >= 1 && host_height * ky <= out.height &&
        std::abs(ky - ideal_y) <= 0.02 * ideal_y) {
      out.scale_x = kx;
      out.scale_y = ky;
      break;
    }
  }
  if (!out.scale_x) return false;  // larger than the window, or no whole pair fits: as usual
  out.rect_width = host_width * out.scale_x;
  out.rect_height = host_height * out.scale_y;
  out.x = (out.width - out.rect_width) / 2;
  out.y = (out.height - out.rect_height) / 2;
  return true;
}

Upscaler CurrentUpscaler() { return Upscaler(g_mode.load(std::memory_order_relaxed)); }
float CurrentSharpness() { return g_sharpness.load(std::memory_order_relaxed); }

bool UpscalePass::Initialize(const rex::ui::vulkan::VulkanDevice* device,
                             RenderingBackend* rendering) {
  device_ = device;
  rendering_ = rendering;
  const auto& dfn = device->functions();
  const VkDevice vk_device = device->device();
  using rex::ui::vulkan::util::CreateShaderModule;
  vs_ = CreateShaderModule(device, kFullscreenVs, sizeof(kFullscreenVs));
  fs_[kClassic] = CreateShaderModule(device, kUpscaleFs, sizeof(kUpscaleFs));
  fs_[kEasu] = CreateShaderModule(device, kEasuFs, sizeof(kEasuFs));
  fs_[kSgsrVariant] = CreateShaderModule(device, kSgsrFs, sizeof(kSgsrFs));
  fs_[kRcas] = CreateShaderModule(device, kRcasFs, sizeof(kRcasFs));
  fs_[kFxaa] = CreateShaderModule(device, kFxaaFs, sizeof(kFxaaFs));
  fs_[kNisVariant] = CreateShaderModule(device, kNisFs, sizeof(kNisFs));
  if (!vs_ || !fs_[kClassic] || !fs_[kEasu] || !fs_[kSgsrVariant] || !fs_[kRcas] ||
      !fs_[kFxaa] || !fs_[kNisVariant]) {
    MANTRA_ERROR("failed to create the upscaler shader modules");
    return false;
  }

  VkSamplerCreateInfo sampler_info = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sampler_info.magFilter = VK_FILTER_LINEAR;
  sampler_info.minFilter = VK_FILTER_LINEAR;
  sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (dfn.vkCreateSampler(vk_device, &sampler_info, nullptr, &sampler_) != VK_SUCCESS) {
    MANTRA_ERROR("failed to create the upscaler sampler");
    return false;
  }

  VkDescriptorSetLayoutBinding binding = {};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  binding.pImmutableSamplers = &sampler_;
  VkDescriptorSetLayoutCreateInfo set_info = {
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = 1;
  set_info.pBindings = &binding;
  VkPushConstantRange push_range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UpscaleConstants)};
  VkPipelineLayoutCreateInfo layout_info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &set_layout_;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &push_range;
  if (dfn.vkCreateDescriptorSetLayout(vk_device, &set_info, nullptr, &set_layout_) !=
          VK_SUCCESS ||
      dfn.vkCreatePipelineLayout(vk_device, &layout_info, nullptr, &pipeline_layout_) !=
          VK_SUCCESS) {
    MANTRA_ERROR("failed to create the upscaler pipeline layout");
    return false;
  }
  return true;
}

void UpscalePass::Shutdown() {
  if (!device_) {
    return;
  }
  const auto& dfn = device_->functions();
  const VkDevice vk_device = device_->device();
  for (auto& [view, entry] : entries_) Retire(entry, 0);
  entries_.clear();
  Retire(fxaa_, 0);
  Trim(UINT64_MAX, UINT64_MAX);
  for (auto& [key, pipeline] : pipelines_) {
    if (pipeline) dfn.vkDestroyPipeline(vk_device, pipeline, nullptr);
  }
  pipelines_.clear();
  if (pipeline_layout_) dfn.vkDestroyPipelineLayout(vk_device, pipeline_layout_, nullptr);
  if (set_layout_) dfn.vkDestroyDescriptorSetLayout(vk_device, set_layout_, nullptr);
  if (sampler_) dfn.vkDestroySampler(vk_device, sampler_, nullptr);
  if (vs_) dfn.vkDestroyShaderModule(vk_device, vs_, nullptr);
  for (VkShaderModule& fs : fs_) {
    if (fs) dfn.vkDestroyShaderModule(vk_device, fs, nullptr);
    fs = VK_NULL_HANDLE;
  }
  pipeline_layout_ = VK_NULL_HANDLE;
  set_layout_ = VK_NULL_HANDLE;
  sampler_ = VK_NULL_HANDLE;
  vs_ = VK_NULL_HANDLE;
  device_ = nullptr;
}

bool UpscalePass::FormatUsable(VkFormat format) {
  if (auto it = formats_.find(format); it != formats_.end()) {
    return it->second;
  }
  VkFormatProperties props = {};
  device_->vulkan_instance()->functions().vkGetPhysicalDeviceFormatProperties(
      device_->physical_device(), format, &props);
  const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
  const bool usable = (props.optimalTilingFeatures & needed) == needed;
  if (!usable) {
    MANTRA_INFO("upscaler: format {} can't be filtered and drawn to; left to the game",
                int32_t(format));
  }
  formats_.emplace(format, usable);
  return usable;
}

VkPipeline UpscalePass::GetPipeline(VkFormat format, Variant variant) {
  const uint64_t key = (uint64_t(format) << 4) | variant;
  if (auto it = pipelines_.find(key); it != pipelines_.end()) {
    return it->second;
  }
  VkPipelineShaderStageCreateInfo stages[2] = {};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vs_;
  stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = fs_[variant];
  stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vertex_input = {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo input_assembly = {
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport = {
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster = {
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = VK_CULL_MODE_NONE;
  raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo multisample = {
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend_attachment = {};
  blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend = {
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = 1;
  blend.pAttachments = &blend_attachment;
  const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;

  VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  PassFormats formats;
  formats.color_count = 1;
  formats.color[0] = format;
  PipelineTarget target;
  VkPipeline pipeline = VK_NULL_HANDLE;
  if (rendering_->PreparePipeline(formats, info, target)) {
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &input_assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = pipeline_layout_;
    VkResult result;
    {
      const auto serial = LockPipelineCreation();
      result = device_->functions().vkCreateGraphicsPipelines(device_->device(), VK_NULL_HANDLE,
                                                              1, &info, nullptr, &pipeline);
    }
    if (result != VK_SUCCESS) {
      MANTRA_ERROR("failed to create an upscaler pipeline (format {}, variant {})",
                   int32_t(format), uint32_t(variant));
      pipeline = VK_NULL_HANDLE;
    }
  }
  pipelines_.emplace(key, pipeline);  // failures too: reported once
  return pipeline;
}

bool UpscalePass::Draw(VkCommandBuffer cmd, VkDescriptorPool pool, Variant variant,
                       VkImageView src, uint32_t src_width, uint32_t src_height,
                       TrackedImage& dst, VkImageView dst_view, Upscaler mode,
                       float sharpness) {
  VkPipeline pipeline = GetPipeline(dst.format, variant);
  if (!pipeline) {
    return false;
  }
  const auto& dfn = device_->functions();
  VkDescriptorSetAllocateInfo alloc_info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  alloc_info.descriptorPool = pool;
  alloc_info.descriptorSetCount = 1;
  alloc_info.pSetLayouts = &set_layout_;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (dfn.vkAllocateDescriptorSets(device_->device(), &alloc_info, &set) != VK_SUCCESS) {
    MANTRA_WARN_ONCE("upscaler: descriptor pool exhausted, left to the game this frame");
    return false;
  }
  VkDescriptorImageInfo image_info = {VK_NULL_HANDLE, src,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = set;
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &image_info;
  dfn.vkUpdateDescriptorSets(device_->device(), 1, &write, 0, nullptr);

  UpscaleConstants c;
  const float in_w = float(src_width), in_h = float(src_height);
  const float out_w = float(dst.host_width), out_h = float(dst.host_height);
  c.src_size[0] = in_w;
  c.src_size[1] = in_h;
  c.dst_size[0] = out_w;
  c.dst_size[1] = out_h;
  c.mode = uint32_t(mode);
  c.sharpness = sharpness;
  if (variant == kEasu) {
    // FsrEasuCon (ffx_fsr1.h): the whole source image is the viewport.
    c.con[0][0] = Bits(in_w / out_w);
    c.con[0][1] = Bits(in_h / out_h);
    c.con[0][2] = Bits(0.5f * in_w / out_w - 0.5f);
    c.con[0][3] = Bits(0.5f * in_h / out_h - 0.5f);
    c.con[1][0] = Bits(1.0f / in_w);
    c.con[1][1] = Bits(1.0f / in_h);
    c.con[1][2] = Bits(1.0f / in_w);
    c.con[1][3] = Bits(-1.0f / in_h);
    c.con[2][0] = Bits(-1.0f / in_w);
    c.con[2][1] = Bits(2.0f / in_h);
    c.con[2][2] = Bits(1.0f / in_w);
    c.con[2][3] = Bits(2.0f / in_h);
    c.con[3][0] = Bits(0.0f);
    c.con[3][1] = Bits(4.0f / in_h);
  } else if (variant == kRcas) {
    // FsrRcasCon: sharpness in stops below the most (0); 1 -> 0, 0.5 -> 1.
    c.con[0][0] = Bits(std::exp2(-2.0f * (1.0f - sharpness)));
  } else if (variant == kNisVariant) {
    // NVScalerUpdateConfig (NIS_Config.h), SDR: sharpness 0..1, the
    // slider's middle (0.5) NIS's default.
    const float slider = sharpness - 0.5f;
    const float max_scale = slider >= 0.0f ? 1.25f : 1.75f;
    const float min_scale = slider >= 0.0f ? 1.25f : 1.0f;
    const float limit_scale = slider >= 0.0f ? 1.25f : 1.0f;
    const float min_contrast = 2.0f, max_contrast = 10.0f;
    const float sharp_start = 0.45f, sharp_end = 0.9f;
    const float strength_min = std::max(0.0f, 0.4f + slider * min_scale * 1.2f);
    const float strength_max = 1.6f + slider * max_scale * 1.8f;
    const float limit_min = std::max(0.1f, 0.14f + slider * limit_scale * 0.32f);
    const float limit_max = 0.5f + slider * limit_scale * 0.6f;
    const float values[14] = {
        2.0f * 1127.0f / 1024.0f,             // kDetectRatio
        64.0f / 1024.0f,                      // kDetectThres
        min_contrast,                         // kMinContrastRatio
        1.0f / (max_contrast - min_contrast), // kRatioNorm
        1.0f,                                 // kContrastBoost
        1.0f / 255.0f,                        // kEps
        sharp_start,                          // kSharpStartY
        1.0f / (sharp_end - sharp_start),     // kSharpScaleY
        strength_min,                         // kSharpStrengthMin
        strength_max - strength_min,          // kSharpStrengthScale
        limit_min,                            // kSharpLimitMin
        limit_max - limit_min,                // kSharpLimitScale
        in_w / out_w,                         // kScaleX
        in_h / out_h,                         // kScaleY
    };
    for (int i = 0; i < 14; ++i) c.con[i / 4][i % 4] = Bits(values[i]);
  }

  TransitionImage(device_, cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, /*discard=*/true);
  PassBegin pass;
  pass.formats.color_count = 1;
  pass.formats.color[0] = dst.format;
  pass.color[0] = {dst_view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  pass.color[0].load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  pass.extent = {dst.host_width, dst.host_height};
  pass.area = {{0, 0}, {dst.host_width, dst.host_height}};
  rendering_->Begin(cmd, pass);
  VkViewport vp = {0.0f, 0.0f, out_w, out_h, 0.0f, 1.0f};
  dfn.vkCmdSetViewport(cmd, 0, 1, &vp);
  dfn.vkCmdSetScissor(cmd, 0, 1, &pass.area);
  dfn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
  dfn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &set,
                              0, nullptr);
  dfn.vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(c), &c);
  dfn.vkCmdDraw(cmd, 3, 1, 0, 0);
  rendering_->End(cmd);
  TransitionImage(device_, cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kSampleStages,
                  VK_ACCESS_SHADER_READ_BIT);
  return true;
}

VkImageView UpscalePass::Get(const Source& source, Host& host) {
  const Upscaler mode = CurrentUpscaler();
  if (mode == Upscaler::kBilinear || !device_ || !source.view || !source.width ||
      !source.height || !source.out_width || !source.out_height ||
      !FormatUsable(source.format)) {
    return VK_NULL_HANDLE;
  }
  // NIS sharpens the finished frame only: in the game's scene its overshoot
  // feeds the bloom (sparkles), so there it only scales.
  const float sharpness = mode == Upscaler::kFsr1                      ? CurrentSharpness()
                          : mode == Upscaler::kNis && !source.scene ? CurrentSharpness()
                                                                       : 0.0f;
  const bool sharpen = mode == Upscaler::kFsr1 && sharpness > 0.0f;  // RCAS
  const uint64_t submission = host.CurrentSubmission();
  Entry& entry = entries_[source.view];
  entry.last_used = submission;
  if (entry.out.image && entry.source == source.image && entry.writes == source.writes &&
      entry.mode == mode && entry.sharpness == sharpness) {
    return entry.out_view;
  }
  // A new size or format, or sharpening switched on: new images.
  if (entry.out.image &&
      (entry.out.format != source.format || entry.out.width != source.out_width ||
       entry.out.height != source.out_height || (sharpen && !entry.mid.image))) {
    Retire(entry, submission);
  }
  const VkImageUsageFlags usage =
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  auto create = [&](TrackedImage& image, VkImageView& view) {
    if (image.image) return true;
    if (!CreateTrackedImage(device_, source.format, VK_IMAGE_ASPECT_COLOR_BIT, source.out_width,
                            source.out_height, VK_SAMPLE_COUNT_1_BIT, usage, nullptr, 0,
                            image)) {
      return false;
    }
    view = CreateImageView(device_, image.image, source.format, VK_IMAGE_ASPECT_COLOR_BIT);
    return view != VK_NULL_HANDLE;
  };
  if (!create(entry.out, entry.out_view) || (sharpen && !create(entry.mid, entry.mid_view))) {
    MANTRA_WARN_ONCE("upscaler: couldn't create its {}x{} picture", source.out_width,
                     source.out_height);
    Retire(entry, submission);
    entries_.erase(source.view);
    return VK_NULL_HANDLE;
  }

  VkDescriptorPool pool = host.ReserveDescriptorSets(sharpen ? 2 : 1);
  VkCommandBuffer cmd = pool ? host.BeginTransferCommands() : VK_NULL_HANDLE;
  if (!cmd) {
    return VK_NULL_HANDLE;
  }
  const Variant variant = mode == Upscaler::kFsr1   ? kEasu
                          : mode == Upscaler::kSgsr ? kSgsrVariant
                          : mode == Upscaler::kNis  ? kNisVariant
                                                    : kClassic;
  TrackedImage& first = sharpen ? entry.mid : entry.out;
  const VkImageView first_view = sharpen ? entry.mid_view : entry.out_view;
  if (!Draw(cmd, pool, variant, source.view, source.width, source.height, first, first_view, mode,
            sharpness) ||
      (sharpen && !Draw(cmd, pool, kRcas, entry.mid_view, entry.mid.width, entry.mid.height,
                        entry.out, entry.out_view, mode, sharpness))) {
    entry.writes = 0;
    entry.source = VK_NULL_HANDLE;
    return VK_NULL_HANDLE;
  }
  entry.source = source.image;
  entry.writes = source.writes;
  entry.mode = mode;
  entry.sharpness = sharpness;
  return entry.out_view;
}

void UpscalePass::ApplyFxaa(TrackedImage& frame, VkImageView view, uint64_t writes,
                            Host& host) {
  if (!FxaaEnabled() || !device_ || !view || !frame.host_width || !frame.host_height ||
      frame.samples != VK_SAMPLE_COUNT_1_BIT || !FormatUsable(frame.format)) {
    return;
  }
  if (fxaa_.source == frame.image && fxaa_.writes == writes) {
    return;  // this frame is smoothed already
  }
  const uint64_t submission = host.CurrentSubmission();
  if (fxaa_.out.image && (fxaa_.out.format != frame.format ||
                          fxaa_.out.host_width != frame.host_width ||
                          fxaa_.out.host_height != frame.host_height)) {
    Retire(fxaa_, submission);
  }
  if (!fxaa_.out.image) {
    if (!CreateTrackedImage(device_, frame.format, VK_IMAGE_ASPECT_COLOR_BIT, frame.host_width,
                            frame.host_height, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            nullptr, 0, fxaa_.out)) {
      MANTRA_WARN_ONCE("FXAA: couldn't create its {}x{} picture", frame.host_width,
                       frame.host_height);
      return;
    }
    fxaa_.out_view =
        CreateImageView(device_, fxaa_.out.image, frame.format, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!fxaa_.out_view) {
      Retire(fxaa_, submission);
      return;
    }
  }
  VkDescriptorPool pool = host.ReserveDescriptorSets(2);
  VkCommandBuffer cmd = pool ? host.BeginTransferCommands() : VK_NULL_HANDLE;
  if (!cmd) {
    return;
  }
  TransitionImage(device_, cmd, frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  // Smoothed into the spare picture, then copied back (nearest at 1:1).
  if (Draw(cmd, pool, kFxaa, view, frame.host_width, frame.host_height, fxaa_.out,
           fxaa_.out_view, Upscaler::kBilinear, 0.0f) &&
      Draw(cmd, pool, kClassic, fxaa_.out_view, frame.host_width, frame.host_height, frame, view,
           Upscaler::kNearest, 0.0f)) {
    fxaa_.source = frame.image;
    fxaa_.writes = writes;
  }
}

void UpscalePass::Retire(Entry& entry, uint64_t submission) {
  Retired retired;
  retired.images[0] = entry.out;
  retired.images[1] = entry.mid;
  retired.views[0] = entry.out_view;
  retired.views[1] = entry.mid_view;
  retired.submission = submission;
  retired_.push_back(retired);
  entry.out = {};
  entry.mid = {};
  entry.out_view = entry.mid_view = VK_NULL_HANDLE;
  entry.source = VK_NULL_HANDLE;
  entry.writes = 0;
}

void UpscalePass::Trim(uint64_t completed_submission, uint64_t current_submission) {
  if (!device_) {
    return;
  }
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (current_submission - it->second.last_used > kUnusedSubmissions ||
        (CurrentUpscaler() == Upscaler::kBilinear && it->second.last_used < current_submission)) {
      Retire(it->second, it->second.last_used);
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
  const auto& dfn = device_->functions();
  std::erase_if(retired_, [&](Retired& retired) {
    if (retired.submission > completed_submission) return false;
    for (uint32_t i = 0; i < 2; ++i) {
      if (retired.views[i]) dfn.vkDestroyImageView(device_->device(), retired.views[i], nullptr);
      DestroyTrackedImage(device_, retired.images[i]);
    }
    return true;
  });
}

}  // namespace mantra

void mantra_set_fxaa(int on) { mantra::g_fxaa = on != 0; }

void mantra_set_window_size(uint32_t width, uint32_t height) {
  mantra::g_window_width = width;
  mantra::g_window_height = height;
}

int mantra_frame_enlarges(double render_scale) {
  return mantra_frame_enlarges_xy(render_scale, render_scale);
}

int mantra_frame_enlarges_xy(double scale_x, double scale_y) {
  const uint32_t width = mantra::g_frame_width.load(std::memory_order_relaxed);
  const uint32_t height = mantra::g_frame_height.load(std::memory_order_relaxed);
  if (!width || !height || !(scale_x > 0.0) || !(scale_y > 0.0)) return -1;
  const auto units = [](double factor) {
    return uint32_t(std::clamp<long>(std::lround(factor * mantra::kScaleOne),
                                     mantra::kMinScaleUnits, mantra::kMaxScaleUnits));
  };
  uint32_t target_width, target_height;
  return mantra::WindowTarget(width, height, mantra::HostSize(width, units(scale_x)),
                              mantra::HostSize(height, units(scale_y)), target_width,
                              target_height)
             ? 1
             : 0;
}

void mantra_set_integer_scaling(int on) {
  if (mantra::g_integer.exchange(on != 0) != (on != 0)) {
    MANTRA_INFO("integer scaling {}", on ? "on" : "off");
  }
}

void mantra_set_upscaler(int mode, double sharpness) {
  mantra::g_mode = mode >= 0 && mode < int(mantra::Upscaler::kCount) ? uint32_t(mode) : 0u;
  mantra::g_sharpness = float(std::clamp(sharpness, 0.0, 1.0));
}
