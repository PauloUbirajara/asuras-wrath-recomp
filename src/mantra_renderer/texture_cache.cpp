#include "texture_cache.h"
#include "texture_decode_bc.h"
#include "buffer_cache.h"
#include "mantra_log.h"
#include "render_targets.h"
#include "vk_image.h"
#include "../platform/platform.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <unordered_set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#include <xxhash.h>
#if defined(__ANDROID__)
#include <unistd.h>
#endif

#include <rex/graphics/pipeline/texture/conversion.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/math.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/instance.h>
#include <rex/ui/vulkan/util.h>

namespace mantra {

namespace xenos = rex::graphics::xenos;
namespace texture_util = rex::graphics::texture_util;
namespace util = rex::ui::vulkan::util;
using rex::graphics::FormatInfo;

namespace {

constexpr uint32_t kPhysicalMask = 0x1FFFFFFF;
constexpr VkPipelineStageFlags kShaderStages =
    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

// How guest blocks become host data. kCopy and kDXT3A keep the guest block
// grid; the others write one host block per texel.
enum Decode : uint8_t {
  kCopy,
  kCTX1,       // 4x4 8-byte blocks -> R8G8 texels
  kDXT3A,      // 4x4 alpha-only blocks -> BC2 with black color
  kR11G11B10,  // k_10_11_11 -> RGBA16
  kR10G11B11,  // k_11_11_10 -> RGBA16
  kDepthUnorm, // k_24_8 -> R32 float
  kDepthFloat, // k_24_8_FLOAT (20e4) -> R32 float
  kYUV,        // 4:2:2 (2x1 blocks, bytes Y0 Cb Y1 Cr) -> RGBA8 (Cr, Y, Cb, 1)
  kYUVSwapped, // 4:2:2, bytes Cb Y0 Cr Y1
  // Without host BC support (texture_decode_bc.h): 4x4 blocks -> texels.
  kBC1,        // -> RGBA8
  kBC2,        // -> RGBA8
  kBC3,        // -> RGBA8
  kBC4,        // -> R8
  kBC5,        // -> R16G16 half floats
  kDXT3AToR8,  // DXT3A's 4-bit alpha -> R8
};

// Which BC formats the host samples (bit n = BCn), else they are decoded.
enum BcSupportBits : uint8_t {
  kBcSupport1 = 1 << 1,
  kBcSupport2 = 1 << 2,
  kBcSupport3 = 1 << 3,
  kBcSupport4 = 1 << 4,
  kBcSupport5 = 1 << 5,
};

struct HostFormat {
  VkFormat format = VK_FORMAT_UNDEFINED;
  Decode decode = kCopy;
  uint32_t host_bpb = 0;  // 0: same as the guest block
  uint32_t component_count = 4;
  // Host channel of guest components X, Y, Z, W.
  VkComponentSwizzle channels[4] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
                                    VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
};

// Guest format -> host format. Xenos keeps component X in the lowest bits of
// packed formats (after the endian swap), so the host format is the one whose
// first channel sits there, permuted through `channels` where Vulkan has no
// matching order.
HostFormat GetHostFormat(const xenos::xe_gpu_texture_fetch_t& fetch, uint8_t bc_support) {
  using F = xenos::TextureFormat;
  using S = xenos::TextureSign;
  HostFormat h;
  const bool all_signed = fetch.sign_x == S::kSigned && fetch.sign_y == S::kSigned &&
                          fetch.sign_z == S::kSigned && fetch.sign_w == S::kSigned;
  const bool x_signed = fetch.sign_x == S::kSigned;
  const bool gamma = fetch.sign_x == S::kGamma;
  auto pick = [](bool s, VkFormat u, VkFormat sn) { return s ? sn : u; };
  switch (rex::graphics::GetBaseFormat(fetch.format)) {
    case F::k_8:
    case F::k_8_A:
    case F::k_8_B:
      h.format = pick(x_signed, VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM);
      h.component_count = 1;
      break;
    case F::k_8_8:
      h.format = pick(fetch.sign_x == S::kSigned && fetch.sign_y == S::kSigned,
                      VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM);
      h.component_count = 2;
      break;
    case F::k_8_8_8_8:
    case F::k_8_8_8_8_A:
      h.format = gamma ? VK_FORMAT_R8G8B8A8_SRGB
                       : pick(all_signed, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM);
      break;
    case F::k_1_5_5_5:
      // X in bits 0..4: B of A1R5G5B5.
      h.format = VK_FORMAT_A1R5G5B5_UNORM_PACK16;
      h.channels[0] = VK_COMPONENT_SWIZZLE_B;
      h.channels[2] = VK_COMPONENT_SWIZZLE_R;
      break;
    case F::k_5_6_5:
      // X in bits 0..4: R of B5G6R5.
      h.format = VK_FORMAT_B5G6R5_UNORM_PACK16;
      h.component_count = 3;
      break;
    case F::k_4_4_4_4:
      // X in bits 0..3: A of R4G4B4A4.
      h.format = VK_FORMAT_R4G4B4A4_UNORM_PACK16;
      h.channels[0] = VK_COMPONENT_SWIZZLE_A;
      h.channels[1] = VK_COMPONENT_SWIZZLE_B;
      h.channels[2] = VK_COMPONENT_SWIZZLE_G;
      h.channels[3] = VK_COMPONENT_SWIZZLE_R;
      break;
    case F::k_2_10_10_10:
      h.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
      break;
    // BC blocks as they are when the host samples them, else decoded to
    // plain texels (RGBA8 keeps the gamma flag through its sRGB variant).
    case F::k_DXT1:
      if (bc_support & kBcSupport1) {
        h.format = gamma ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
      } else {
        h.format = gamma ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        h.decode = kBC1;
        h.host_bpb = 4;
      }
      break;
    case F::k_DXT2_3:
      if (bc_support & kBcSupport2) {
        h.format = gamma ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK;
      } else {
        h.format = gamma ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        h.decode = kBC2;
        h.host_bpb = 4;
      }
      break;
    case F::k_DXT4_5:
      if (bc_support & kBcSupport3) {
        h.format = gamma ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
      } else {
        h.format = gamma ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        h.decode = kBC3;
        h.host_bpb = 4;
      }
      break;
    case F::k_DXN:
      if (bc_support & kBcSupport5) {
        h.format = VK_FORMAT_BC5_UNORM_BLOCK;
      } else {
        // Half floats, not R8G8: these are mostly normal maps, and 8 bits
        // bands the lighting (skin, hair).
        h.format = VK_FORMAT_R16G16_SFLOAT;
        h.decode = kBC5;
        h.host_bpb = 4;
      }
      h.component_count = 2;
      break;
    case F::k_DXT5A:
      if (bc_support & kBcSupport4) {
        h.format = VK_FORMAT_BC4_UNORM_BLOCK;
      } else {
        h.format = VK_FORMAT_R8_UNORM;
        h.decode = kBC4;
        h.host_bpb = 1;
      }
      h.component_count = 1;
      break;
    case F::k_16:
      h.format = pick(x_signed, VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM);
      h.component_count = 1;
      break;
    case F::k_16_16:
      h.format = pick(fetch.sign_x == S::kSigned && fetch.sign_y == S::kSigned,
                      VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM);
      h.component_count = 2;
      break;
    case F::k_16_16_16_16:
      h.format = pick(all_signed, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM);
      break;
    case F::k_16_FLOAT:
      h.format = VK_FORMAT_R16_SFLOAT;
      h.component_count = 1;
      break;
    case F::k_16_16_FLOAT:
      h.format = VK_FORMAT_R16G16_SFLOAT;
      h.component_count = 2;
      break;
    case F::k_16_16_16_16_FLOAT:
      h.format = VK_FORMAT_R16G16B16A16_SFLOAT;
      break;
    case F::k_32_FLOAT:
      h.format = VK_FORMAT_R32_SFLOAT;
      h.component_count = 1;
      break;
    case F::k_32_32_FLOAT:
      h.format = VK_FORMAT_R32G32_SFLOAT;
      h.component_count = 2;
      break;
    case F::k_32_32_32_32_FLOAT:
      h.format = VK_FORMAT_R32G32B32A32_SFLOAT;
      break;
    case F::k_10_11_11:
    case F::k_11_11_10:
      h.format = pick(all_signed || (x_signed && fetch.sign_y == S::kSigned &&
                                     fetch.sign_z == S::kSigned),
                      VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM);
      h.decode = rex::graphics::GetBaseFormat(fetch.format) == F::k_10_11_11 ? kR11G11B10
                                                                              : kR10G11B11;
      h.host_bpb = 8;
      h.component_count = 3;
      break;
    case F::k_24_8:
    case F::k_24_8_FLOAT:
      h.format = VK_FORMAT_R32_SFLOAT;
      h.decode = fetch.format == F::k_24_8 ? kDepthUnorm : kDepthFloat;
      h.host_bpb = 4;
      h.component_count = 1;
      break;
    case F::k_CTX1:
      h.format = VK_FORMAT_R8G8_UNORM;
      h.decode = kCTX1;
      h.host_bpb = 2;
      h.component_count = 2;
      break;
    case F::k_DXT3A:
      if (bc_support & kBcSupport2) {
        h.format = VK_FORMAT_BC2_UNORM_BLOCK;
        h.decode = kDXT3A;
        h.host_bpb = 16;
        h.channels[0] = VK_COMPONENT_SWIZZLE_A;
      } else {
        h.format = VK_FORMAT_R8_UNORM;
        h.decode = kDXT3AToR8;
        h.host_bpb = 1;
      }
      h.component_count = 1;
      break;
    case F::k_Cr_Y1_Cb_Y0_REP:
    case F::k_Y1_Cr_Y0_Cb_REP:
      h.format = VK_FORMAT_R8G8B8A8_UNORM;
      h.decode = fetch.format == F::k_Cr_Y1_Cb_Y0_REP ? kYUV : kYUVSwapped;
      h.host_bpb = 4;
      h.component_count = 3;
      break;
    default:
      break;
  }
  return h;
}

VkSamplerAddressMode AddressMode(xenos::ClampMode mode, bool mirror_clamp_supported) {
  using C = xenos::ClampMode;
  switch (mode) {
    case C::kRepeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case C::kMirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case C::kClampToEdge:
    case C::kClampToHalfway: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case C::kMirrorClampToEdge:
    case C::kMirrorClampToHalfway:
    case C::kMirrorClampToBorder:
      return mirror_clamp_supported ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE
                                    : VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case C::kClampToBorder: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
  }
  return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

// Guest component selected by a 3-bit swizzle value -> host component.
VkComponentSwizzle SwizzleComponent(uint32_t select, const uint8_t channels[4],
                                    uint32_t component_count) {
  if (select == xenos::XE_GPU_TEXTURE_SWIZZLE_0) return VK_COMPONENT_SWIZZLE_ZERO;
  if (select >= xenos::XE_GPU_TEXTURE_SWIZZLE_1) return VK_COMPONENT_SWIZZLE_ONE;
  // Components a format doesn't have repeat its last one.
  select = std::min(select, component_count - 1);
  return VkComponentSwizzle(channels[select]);
}

// Fixed-point component of `bits` bits -> 16-bit UNORM/SNORM.
uint16_t ExpandComponent(uint32_t value, uint32_t bits, bool is_signed) {
  if (!is_signed) {
    const uint32_t max = (1u << bits) - 1;
    return uint16_t((value * 65535u + max / 2) / max);
  }
  int32_t v = int32_t(value << (32 - bits)) >> (32 - bits);
  const int32_t max = (1 << (bits - 1)) - 1;
  v = std::max(v, -max);
  return uint16_t(int16_t((v * 32767 + (v < 0 ? -max / 2 : max / 2)) / max));
}

// Decodes one guest block (already endian-swapped) into host blocks laid out
// row by row, `blocks_x` per row.
void DecodeBlock(Decode decode, bool is_signed, const uint8_t* src, uint8_t* dst,
                 uint32_t blocks_x) {
  uint32_t word;
  std::memcpy(&word, src, 4);
  switch (decode) {
    case kCTX1:
      rex::graphics::texture_conversion::ConvertTexelCTX1ToR8G8(xenos::Endian::kNone, dst, src,
                                                               blocks_x * 2);
      break;
    case kDXT3A:
      rex::graphics::texture_conversion::ConvertTexelDXT3AToDXT3(xenos::Endian::kNone, dst, src,
                                                                16);
      break;
    case kR11G11B10:
    case kR10G11B11: {
      const uint32_t bx = decode == kR11G11B10 ? 11 : 10, bz = decode == kR11G11B10 ? 10 : 11;
      const uint16_t out[4] = {
          ExpandComponent(word & ((1u << bx) - 1), bx, is_signed),
          ExpandComponent((word >> bx) & 0x7FF, 11, is_signed),
          ExpandComponent(word >> (bx + 11), bz, is_signed),
          uint16_t(is_signed ? 0x7FFF : 0xFFFF)};
      std::memcpy(dst, out, 8);
      break;
    }
    case kDepthUnorm: {
      const float depth = float(word >> 8) * (1.0f / 16777215.0f);
      std::memcpy(dst, &depth, 4);
      break;
    }
    case kDepthFloat: {
      const float depth = xenos::Float20e4To32(word >> 8);
      std::memcpy(dst, &depth, 4);
      break;
    }
    case kYUV:
    case kYUVSwapped: {
      // kYUV bytes: Y0 Cb Y1 Cr; kYUVSwapped: Cb Y0 Cr Y1.
      const bool swapped = decode == kYUVSwapped;
      const uint8_t y0 = src[swapped ? 1 : 0], cb = src[swapped ? 0 : 1];
      const uint8_t y1 = src[swapped ? 3 : 2], cr = src[swapped ? 2 : 3];
      const uint8_t out[8] = {cr, y0, cb, 255, cr, y1, cb, 255};
      std::memcpy(dst, out, 8);
      break;
    }
    case kBC1: bc::DecodeBC1(src, dst, blocks_x * 4); break;
    case kBC2: bc::DecodeBC2(src, dst, blocks_x * 4); break;
    case kBC3: bc::DecodeBC3(src, dst, blocks_x * 4); break;
    case kBC4: bc::DecodeBC4(src, dst, blocks_x); break;
    case kBC5: bc::DecodeBC5Half(src, dst, blocks_x * 4); break;
    case kDXT3AToR8:
      // 4 rows of 4 4-bit alphas (as BC2's alpha half).
      for (uint32_t y = 0; y < 4; ++y) {
        const uint32_t row = uint32_t(src[2 * y]) | (uint32_t(src[2 * y + 1]) << 8);
        for (uint32_t x = 0; x < 4; ++x) dst[y * blocks_x + x] = uint8_t(((row >> (4 * x)) & 15) * 17);
      }
      break;
    case kCopy:
      break;
  }
}

// Xenos 2D tiled offset of block (x, y), as texture_util::GetTiledOffset2D,
// inlined for the untile loops.
inline uint32_t TiledOffset2D(uint32_t x, uint32_t y, uint32_t pitch, uint32_t bpb_log2) {
  pitch = (pitch + 31) & ~31u;
  const int32_t ix = int32_t(x), iy = int32_t(y);
  const int32_t macro = ((ix >> 5) + (iy >> 5) * int32_t(pitch >> 5)) << (bpb_log2 + 7);
  const int32_t micro = ((ix & 7) + ((iy & 0xE) << 2)) << bpb_log2;
  const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((iy & 1) << 4);
  return uint32_t(((offset & ~0x1FF) << 3) + ((iy & 16) << 7) + ((offset & 0x1C0) << 2) +
                  (((((iy & 8) >> 2) + (ix >> 3)) & 3) << 6) + (offset & 0x3F));
}

// Copies one row of `blocks` guest blocks starting at block (x0, y) out of a
// 2D-tiled level at `slice` in `source` to `out`, packed. In a tiled row the
// blocks of each aligned 16-byte run (8 for 1-byte blocks) are contiguous, so
// it copies a run at a time. Blocks past the end of `source` are left alone.
inline void UntileRow2D(const uint8_t* source, size_t source_size, uint64_t slice, uint8_t* out,
                        uint32_t blocks, uint32_t x0, uint32_t y, uint32_t pitch_blocks,
                        uint32_t bpb_log2) {
  const uint32_t bpb = 1u << bpb_log2;
  const uint32_t run = bpb_log2 == 0 ? 8u : 16u >> bpb_log2;
  for (uint32_t x = 0; x < blocks;) {
    const uint32_t sx = x0 + x;
    const uint32_t n = std::min(run - (sx & (run - 1)), blocks - x);
    const uint64_t offset = slice + TiledOffset2D(sx, y, pitch_blocks, bpb_log2);
    const uint64_t bytes = uint64_t(n) * bpb;
    if (offset + bytes <= source_size) {
      std::memcpy(out + uint64_t(x) * bpb, source + offset, bytes);
    } else if (offset < source_size) {
      const uint64_t whole = (source_size - offset) / bpb * bpb;
      std::memcpy(out + uint64_t(x) * bpb, source + offset, whole);
    }
    x += n;
  }
}

}  // namespace

size_t TextureCache::KeyHash::operator()(const Key& key) const {
  return size_t(XXH3_64bits(&key, sizeof(key)));
}

bool TextureCache::Initialize(const rex::ui::vulkan::VulkanDevice* device, BufferCache* watcher,
                              ResolvedSurfaces* resolved) {
  device_ = device;
  watcher_ = watcher;
  resolved_ = resolved;
  {
#if defined(__ANDROID__)
    // BC is often decoded to RGBA8 there (4-8x larger), so the budget follows
    // the phone's RAM: 256 MB thrashed big scenes on 12 GB phones.
    const long pages = sysconf(_SC_PHYS_PAGES), page_size = sysconf(_SC_PAGE_SIZE);
    const uint64_t ram = pages > 0 && page_size > 0 ? uint64_t(pages) * uint64_t(page_size) : 0;
    uint64_t budget_mb = ram >= (15ull << 29) ? 1024 : ram >= (11ull << 29) ? 512 : 256;
    std::string source = ram ? fmt::format("{:.1f} GiB RAM", ram / 1073741824.0) : "RAM unknown";
#else
    uint64_t budget_mb = 1024;
    std::string source = "default";
#endif
    if (const char* env = std::getenv("MANTRA_TEXTURE_BUDGET_MB"); env && *env) {
      budget_mb = std::max<uint64_t>(std::strtoull(env, nullptr, 10), 16);
      source = "MANTRA_TEXTURE_BUDGET_MB";
    }
    budget_ = budget_mb << 20;
    MANTRA_INFO("textures: {} MB cache budget ({})", budget_mb, source);
  }
  // Not in the SDK's device function table.
  cmd_copy_image_ = reinterpret_cast<PFN_vkCmdCopyImage>(
      device->vulkan_instance()->functions().vkGetDeviceProcAddr(device->device(),
                                                                 "vkCmdCopyImage"));
  // BC formats the GPU samples (most desktop GPUs: all; most Android ones:
  // none). The rest are decoded on load. MANTRA_FORCE_BC_DECODE=1 decodes
  // all of them, for testing; =bc1,bc5 (any of bc1..bc5) only those.
  const char* force = std::getenv("MANTRA_FORCE_BC_DECODE");
  bc_support_ = 0;
  uint8_t forced = 0;
  if (force && *force && *force != '0') {
    const std::string_view list = force;
    forced = kBcSupport1 | kBcSupport2 | kBcSupport3 | kBcSupport4 | kBcSupport5;
    if (list.find("bc") != std::string_view::npos) {
      forced = 0;
      if (list.find("bc1") != std::string_view::npos) forced |= kBcSupport1;
      if (list.find("bc2") != std::string_view::npos) forced |= kBcSupport2;
      if (list.find("bc3") != std::string_view::npos) forced |= kBcSupport3;
      if (list.find("bc4") != std::string_view::npos) forced |= kBcSupport4;
      if (list.find("bc5") != std::string_view::npos) forced |= kBcSupport5;
    }
  }
  if (forced != (kBcSupport1 | kBcSupport2 | kBcSupport3 | kBcSupport4 | kBcSupport5)) {
    const auto& ifn = device->vulkan_instance()->functions();
    const std::pair<VkFormat, uint8_t> formats[] = {
        {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, kBcSupport1}, {VK_FORMAT_BC2_UNORM_BLOCK, kBcSupport2},
        {VK_FORMAT_BC3_UNORM_BLOCK, kBcSupport3},      {VK_FORMAT_BC4_UNORM_BLOCK, kBcSupport4},
        {VK_FORMAT_BC5_UNORM_BLOCK, kBcSupport5}};
    for (const auto& [format, bit] : formats) {
      VkFormatProperties props = {};
      ifn.vkGetPhysicalDeviceFormatProperties(device->physical_device(), format, &props);
      if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) bc_support_ |= bit;
    }
    bc_support_ &= uint8_t(~forced);
  }
  if (bc_support_ != (kBcSupport1 | kBcSupport2 | kBcSupport3 | kBcSupport4 | kBcSupport5)) {
    MANTRA_INFO("textures: BC formats decoded on load (host support mask {:#x}{})", bc_support_,
                force && *force && *force != '0' ? ", MANTRA_FORCE_BC_DECODE" : "");
  }
  // Texture resolution (launcher: Settings > Display): MANTRA_TEXTURE_RESOLUTION
  // = full, half, quarter, eighth (or 1, 0.5, 0.25, 0.125), or auto (the
  // default: full, then lower while the textures don't fit the cache budget;
  // see auto_drop_). Each step loads decoded BC textures (decoding makes them
  // 4-8x larger than on the Xbox) from their next smaller mip level: 4x less
  // memory and upload per step.
  {
    const char* res = std::getenv("MANTRA_TEXTURE_RESOLUTION");
    const std::string_view mode = res && *res ? res : "auto";
    if (mode == "full") {
      texture_drop_levels_ = 0;
    } else if (mode == "half") {
      texture_drop_levels_ = 1;
    } else if (mode == "quarter") {
      texture_drop_levels_ = 2;
    } else if (mode == "eighth") {
      texture_drop_levels_ = 3;
    } else if (const double v = std::strtod(res ? res : "", nullptr); v > 0.0) {
      texture_drop_levels_ =
          uint32_t(std::clamp(std::lround(-std::log2(std::min(v, 1.0))), 0L, long(kMaxDropLevels)));
    } else {
      texture_drop_levels_ = 0;  // auto: full size until the textures don't fit
      auto_drop_ = true;
    }
    if (texture_drop_levels_) {
      MANTRA_INFO("textures: decoded BC textures at 1/{} resolution, down to {} px ({})",
                  1u << texture_drop_levels_, kDropMinSize, mode);
    }
  }
  // Load helpers: up to 3 besides the render thread (the game's own threads
  // need cores too), fewer on small CPUs.
  {
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    unsigned helpers = std::min(3u, cores > 2 ? cores / 2 - 1 : 0u);
    if (const char* env = std::getenv("MANTRA_TEXTURE_THREADS"); env && *env) {
      helpers = std::min(16u, unsigned(std::strtoul(env, nullptr, 10)));
    }
    workers_.Start(helpers);
    const char* rh = std::getenv("MANTRA_TEXTURE_RELOAD_HASH");
    reload_hash_ = !(rh && *rh == '0');
    MANTRA_INFO("textures: {} load helper threads{}", helpers,
                reload_hash_ ? "" : ", reload on every CPU write");
  }
  return true;
}

void TextureCache::Shutdown() {
  workers_.Stop();
  if (!device_) {
    return;
  }
  const auto& dfn = device_->functions();
  const VkDevice device = device_->device();
  for (auto& [key, texture] : textures_) {
    for (auto& [swizzle, view] : texture->views) dfn.vkDestroyImageView(device, view, nullptr);
    if (texture->image) dfn.vkDestroyImage(device, texture->image, nullptr);
    FreeDeviceMemory(device_, texture->memory);
  }
  textures_.clear();
  for (auto& retired : retired_images_) DestroyImage(retired.image, retired.memory, retired.views);
  retired_images_.clear();
  texture_bytes_ = retired_bytes_ = 0;
  for (auto& [key, sampler] : samplers_) dfn.vkDestroySampler(device, sampler, nullptr);
  samplers_.clear();
  resolves_.clear();
  device_ = nullptr;
}

void TextureCache::DestroyImage(VkImage image, VkDeviceMemory memory,
                                const std::vector<VkImageView>& views) {
  const auto& dfn = device_->functions();
  const VkDevice device = device_->device();
  for (VkImageView view : views) dfn.vkDestroyImageView(device, view, nullptr);
  if (image) dfn.vkDestroyImage(device, image, nullptr);
  FreeDeviceMemory(device_, memory);
}

void TextureCache::Trim(uint64_t completed, uint64_t current) {
  if (!device_) {
    return;
  }
  // Retired images the GPU no longer reads.
  if (!retired_images_.empty()) {
    auto keep = retired_images_.begin();
    for (auto& retired : retired_images_) {
      if (retired.submission <= completed) {
        DestroyImage(retired.image, retired.memory, retired.views);
        retired_bytes_ -= std::min(retired_bytes_, retired.bytes);
      } else {
        *keep++ = std::move(retired);
      }
    }
    retired_images_.erase(keep, retired_images_.end());
  }

  // System memory (Mali and most phone GPUs use it for textures): read about
  // every half second; below the threshold the budget is halved.
  if (current >= next_memory_check_) {
    next_memory_check_ = current + 30;
#if defined(__ANDROID__)
    constexpr uint64_t kLowMemory = 600ull << 20;
#else
    constexpr uint64_t kLowMemory = 400ull << 20;
#endif
    const uint64_t available = asura::platform::AvailableMemoryBytes();
    const bool low = available && available < kLowMemory;
    if (low != low_memory_) {
      low_memory_ = low;
      MANTRA_INFO("textures: system memory {} ({} MB available, cache {:.1f} MB in {} textures)",
                  low ? "low, halving the cache budget" : "recovered", available >> 20,
                  texture_bytes_ / 1048576.0, textures_.size());
    }
  }
  const uint64_t budget = low_memory_ ? budget_ / 2 : budget_;
  if (auto_drop_ && texture_drop_levels_ && !low_memory_ && texture_bytes_ < budget / 8) {
    // Plenty of room for a minute: a level up (4x the memory still fits).
    if (!roomy_since_) {
      roomy_since_ = current;
    } else if (current - roomy_since_ >= 1800 && current >= next_drop_change_) {
      --texture_drop_levels_;
      next_drop_change_ = current + 1800;
      roomy_since_ = 0;
      MANTRA_INFO("textures: automatic resolution up to 1/{} ({:.1f} MB of {} MB in use)",
                  1u << texture_drop_levels_, texture_bytes_ / 1048576.0, budget >> 20);
    }
  } else {
    roomy_since_ = 0;
  }
  if (texture_bytes_ <= budget) {
    return;
  }
  // Evict down to 7/8 of the budget, least recently used first, never a
  // texture bound in the last kMinIdle submissions (the frames in flight and
  // the working set of the current scene).
  constexpr uint64_t kMinIdle = 60;
  std::vector<std::pair<uint64_t, const Key*>> candidates;
  candidates.reserve(textures_.size());
  for (const auto& [key, texture] : textures_) {
    if (texture->last_used <= completed && texture->last_used + kMinIdle <= current) {
      candidates.emplace_back(texture->last_used, &key);
    }
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  const uint64_t target = budget - budget / 8;
  uint64_t freed = 0, count = 0;
  for (const auto& [last_used, key] : candidates) {
    if (texture_bytes_ <= target) break;
    auto it = textures_.find(*key);
    Texture& texture = *it->second;
    std::vector<VkImageView> views;
    for (auto& [swizzle, view] : texture.views) views.push_back(view);
    DestroyImage(texture.image, texture.memory, views);
    texture_bytes_ -= std::min(texture_bytes_, texture.bytes);
    freed += texture.bytes;
    ++count;
    textures_.erase(it);
  }
  // Still over after evicting all it may: the scene's own textures don't
  // fit. Automatic: a level down (a quarter of the memory per texture).
  if (auto_drop_ && texture_bytes_ > target && texture_drop_levels_ < kMaxDropLevels &&
      current >= next_drop_change_) {
    ++texture_drop_levels_;
    next_drop_change_ = current + 300;
    MANTRA_INFO("textures: automatic resolution down to 1/{} ({:.1f} MB over the {} MB budget{})",
                1u << texture_drop_levels_, (texture_bytes_ - target) / 1048576.0, budget >> 20,
                low_memory_ ? ", system memory low" : "");
  }
  if (count) {
    stats_.evictions += count;
    stats_.evicted_bytes += freed;
    MANTRA_DEBUG("textures: evicted {} ({:.1f} MB) over the {} MB budget; {} left, {:.1f} MB",
                 count, freed / 1048576.0, budget >> 20, textures_.size(),
                 texture_bytes_ / 1048576.0);
  }
}

uint64_t TextureCache::GuestDataHash(const Texture& texture) const {
  uint64_t hash = 0;
  if (texture.base_length && uint64_t(texture.base_start) + texture.base_length <= uint64_t(kPhysicalMask) + 1) {
    if (const uint8_t* src = watcher_->Translate(texture.base_start))
      hash = XXH3_64bits_withSeed(src, texture.base_length, hash);
  }
  if (texture.mip_length && uint64_t(texture.mip_start) + texture.mip_length <= uint64_t(kPhysicalMask) + 1) {
    if (const uint8_t* src = watcher_->Translate(texture.mip_start))
      hash = XXH3_64bits_withSeed(src, texture.mip_length, hash);
  }
  return hash;
}

// --- Lookup -----------------------------------------------------------------

TextureCache::Binding TextureCache::Get(const xenos::xe_gpu_texture_fetch_t& fetch, Host& host) {
  Binding binding;
  const bool stacked = fetch.dimension == xenos::DataDimension::k2DOrStacked && fetch.stacked &&
                       fetch.size_2d.stack_depth > 0;
  binding.dimension = fetch.dimension == xenos::DataDimension::kCube ? kCube
                      : fetch.dimension == xenos::DataDimension::k3D || stacked ? k3D
                                                                                 : k2D;
  binding.sampler = GetSampler(fetch);

  // Data-describing parts of the fetch constant (no sampler state, swizzle).
  Key key;
  key.words[0] = fetch.dword_0 & ~((0x1FFu << 10) | 0x3u);  // drop clamp modes, type
  key.words[1] = fetch.dword_1;
  key.words[2] = fetch.dword_2;
  key.words[3] = 0;
  key.words[4] = fetch.dword_4 & (0xFFu << 2);  // mip min/max levels
  key.words[5] = fetch.dword_5 & ~0x1FFu;       // dimension, packed mips, mip address

  auto [it, inserted] = textures_.try_emplace(key);
  if (inserted) {
    it->second = std::make_unique<Texture>();
  }
  Texture& texture = *it->second;
  current_submission_ = host.CurrentSubmission();
  const uint64_t previously_used = texture.last_used;
  texture.last_used = current_submission_;
  if (inserted) {
    HostFormat host_format = GetHostFormat(fetch, bc_support_);
    {
      // Resolved fixed16 render targets hold signed bits (value / 32). An
      // unsigned fetch of them reads a slightly negative value as almost 1.0
      // (x64 after the bias): the console's math doesn't produce those
      // negatives, ours can (rounding), and they show as saturated blocks
      // in blurred passes (Episode 2's green reflections). Read them signed;
      // non-negative values read the same either way.
      // Debug: MANTRA_FIXED16_UNSIGNED=1 keeps the unsigned view.
      static const bool keep_unsigned = std::getenv("MANTRA_FIXED16_UNSIGNED") != nullptr;
      const uint32_t base = (fetch.base_address << 12) & kPhysicalMask;
      if (!keep_unsigned && base && ResolvedValid(base)) {
        switch (host_format.format) {
          case VK_FORMAT_R16_UNORM: host_format.format = VK_FORMAT_R16_SNORM; break;
          case VK_FORMAT_R16G16_UNORM: host_format.format = VK_FORMAT_R16G16_SNORM; break;
          case VK_FORMAT_R16G16B16A16_UNORM:
            if (!host_format.decode) host_format.format = VK_FORMAT_R16G16B16A16_SNORM;
            break;
          default: break;
        }
      }
    }
    texture.format = host_format.format;
    texture.component_count = host_format.component_count;
    for (uint32_t i = 0; i < 4; ++i) texture.channels[i] = uint8_t(host_format.channels[i]);
    texture.decode = host_format.decode;
    texture.host_bpb = uint8_t(host_format.host_bpb);
    texture.dimension = binding.dimension;
    texture.stacked = stacked;
    {
      uint32_t w1, h1, d1;
      texture_util::GetSubresourcesFromFetchConstant(fetch, &w1, &h1, &d1, nullptr, nullptr,
                                                     nullptr, nullptr);
      MANTRA_DEBUG("texture {:08X}: format {} dimension {} {}x{}x{} tiled {} sign {} swizzle {:03o}",
                   fetch.base_address << 12, uint32_t(fetch.format), uint32_t(fetch.dimension),
                   w1 + 1, h1 + 1, d1 + 1, uint32_t(fetch.tiled), uint32_t(fetch.sign_x),
                   uint32_t(fetch.swizzle));
    }
    if (texture.format == VK_FORMAT_UNDEFINED) {
      texture.unsupported = true;
      const uint32_t format = uint32_t(fetch.format) & 63;
      if (!(unsupported_logged_ & (uint64_t(1) << format))) {
        unsupported_logged_ |= uint64_t(1) << format;
        MANTRA_INFO("texture format {} not supported yet (placeholder)", format);
      }
    }
  }
  if (texture.unsupported) {
    ++stats_.unsupported;
    return binding;
  }

  const uint32_t base_address = (fetch.base_address << 12) & kPhysicalMask;
  bool ready = texture.initialized;
  bool from_resolve = false;
  ResolvedSurface* direct = nullptr;
  if (base_address && ResolvedValid(base_address)) {
    from_resolve = CopyFromResolved(texture, fetch, base_address, host, direct);
    if (from_resolve) {
      ready = true;
      ++stats_.resolved_binds;
      stats_.resolved_direct += direct != nullptr;
    } else {
      ++stats_.resolve_mismatches;
    }
  }
  // Debug: MANTRA_TEXTURE_HASH_CHECK rehashes the guest data every 16th bind
  // and reloads (logging the address) when it changed without the page
  // watch noticing, e.g. data written by host-side file I/O.
  static const bool hash_check = std::getenv("MANTRA_TEXTURE_HASH_CHECK") != nullptr;
  bool stale = false;
  if (hash_check && !from_resolve && texture.initialized &&
      texture.resolved_image == VK_NULL_HANDLE && (++texture.hash_check_counter & 15) == 0) {
    const uint64_t hash = GuestDataHash(texture);
    if (hash != texture.content_hash) {
      MANTRA_INFO("texture {:08X}: guest data changed without a watch hit; reloading",
                  texture.base_start);
      stale = true;
    }
  }
  const bool from_memory = !from_resolve && texture.initialized &&
                           texture.resolved_image == VK_NULL_HANDLE;
  bool cpu_written = false;
  if (from_memory && texture.volatile_data) {
    // Hashed instead of watched (see Texture::volatile_data).
    const uint64_t submission = host.CurrentSubmission();
    if (texture.hashed_submission != submission) {
      texture.hashed_submission = submission;
      ++stats_.volatile_hashes;
      if (GuestDataHash(texture) != texture.content_hash) {
        stale = true;
        texture.unchanged_hashes = 0;
      } else if (++texture.unchanged_hashes >= kVolatileSettle) {
        // Settled: watch it again, then confirm nothing changed meanwhile.
        texture.volatile_data = false;
        texture.quick_reloads = 0;
        texture.epoch = watcher_->WatchRange(texture.base_start, texture.base_length);
        watcher_->WatchRange(texture.mip_start, texture.mip_length);
        texture.base_checked = texture.mip_checked = texture.epoch;
        stale = GuestDataHash(texture) != texture.content_hash;
      }
    }
  } else if (from_memory && !stale) {
    cpu_written = !watcher_->RangeUnchanged(texture.base_start, texture.base_length,
                                            texture.epoch, texture.base_checked) ||
                  !watcher_->RangeUnchanged(texture.mip_start, texture.mip_length, texture.epoch,
                                            texture.mip_checked);
  }
  if (cpu_written && reload_hash_) {
    // Pages are watched, not bytes: writes next to the texture, or the game
    // rewriting the same data, need no reload. Watch again first, then
    // hash, so a write racing the hash is caught next time.
    texture.epoch = watcher_->WatchRange(texture.base_start, texture.base_length);
    watcher_->WatchRange(texture.mip_start, texture.mip_length);
    texture.base_checked = texture.mip_checked = texture.epoch;
    if (GuestDataHash(texture) == texture.content_hash) {
      cpu_written = false;
      ++stats_.unchanged_writes;
    }
  }
  if (cpu_written) {
    const uint64_t submission = host.CurrentSubmission();
    texture.quick_reloads = submission - texture.last_reload_submission <= kVolatileGap
                                ? uint8_t(std::min<uint32_t>(texture.quick_reloads + 1u, 255u))
                                : 1;
    texture.last_reload_submission = submission;
    // Debug: MANTRA_NO_VOLATILE_TEXTURES=1 keeps page-watching them.
    static const bool no_volatile = std::getenv("MANTRA_NO_VOLATILE_TEXTURES") != nullptr;
    if (!no_volatile && texture.quick_reloads >= kVolatileReloads) {
      texture.volatile_data = true;
      texture.unchanged_hashes = 0;
      texture.hashed_submission = submission;  // the reload below hashes it
      ++stats_.volatile_marks;
      MANTRA_DEBUG("texture {:08X}: rewritten every frame; hashing instead of watching",
                   texture.base_start);
    }
  }
  // Loaded at another texture resolution (auto_drop_): reload, a few per
  // submission so a change doesn't stall one frame with every texture.
  bool redrop = false;
  if (auto_drop_ && from_memory && !stale && !cpu_written && texture.max_drop &&
      texture.drop != std::min<uint32_t>(texture_drop_levels_, texture.max_drop)) {
    const uint64_t submission = host.CurrentSubmission();
    if (drop_reload_submission_ != submission) {
      drop_reload_submission_ = submission;
      drop_reloads_ = 0;
    }
    if (drop_reloads_ < kDropReloadsPerSubmission) {
      ++drop_reloads_;
      redrop = true;
    }
  }
  if (!from_resolve && (stale || cpu_written || redrop || !from_memory)) {
    if (from_memory) {
      ++stats_.reloads;
    }
    ready = LoadFromMemory(texture, previously_used, fetch, host);
    // Loading may have submitted: the draw binding it is in this submission.
    current_submission_ = host.CurrentSubmission();
    texture.last_used = current_submission_;
  }
  if (!ready) {
    return binding;
  }
  binding.view = direct ? GetSurfaceView(*direct, texture, fetch.swizzle)
                        : GetView(texture, fetch.swizzle);
  binding.width = direct ? direct->image.width : texture.width;
  binding.height = direct ? direct->image.height : texture.height;
  if (from_resolve) {
    using F = xenos::TextureFormat;
    const F base = rex::graphics::GetBaseFormat(fetch.format);
    // Debug: MANTRA_NO_FIXED16_BIAS=1 reads them unscaled.
    static const bool no_bias = std::getenv("MANTRA_NO_FIXED16_BIAS") != nullptr;
    if (!no_bias && (base == F::k_16 || base == F::k_16_16 || base == F::k_16_16_16_16)) {
      // SNORM views read value / 32; UNORM views of the same bits read
      // value * 1024 / 65535 (non-negative values only).
      const bool snorm = texture.format == VK_FORMAT_R16_SNORM ||
                         texture.format == VK_FORMAT_R16G16_SNORM ||
                         texture.format == VK_FORMAT_R16G16B16A16_SNORM;
      binding.exp_bias = snorm ? 5 : 6;
      static std::unordered_set<uint64_t> logged;
      const uint64_t log_key = (uint64_t(base_address) << 8) | (uint32_t(fetch.sign_x) << 6) |
                               (uint32_t(fetch.sign_y) << 4) | (uint32_t(fetch.sign_z) << 2) |
                               uint32_t(fetch.sign_w);
      if (logged.insert(log_key).second) {
        MANTRA_DEBUG("fixed16 resolve read {:08X} fmt {} sign {}{}{}{} -> {}", base_address,
                    uint32_t(fetch.format), uint32_t(fetch.sign_x), uint32_t(fetch.sign_y),
                    uint32_t(fetch.sign_z), uint32_t(fetch.sign_w), snorm ? "snorm" : "unorm");
      }
    }
  }
  return binding;
}

// --- Loading ----------------------------------------------------------------

void TextureCache::RetireImage(Texture& texture) {
  RetiredImage retired{texture.image, texture.memory, {}, texture.bytes, current_submission_};
  for (auto& [swizzle, view] : texture.views) retired.views.push_back(view);
  retired_images_.push_back(std::move(retired));
  texture_bytes_ -= std::min(texture_bytes_, texture.bytes);
  retired_bytes_ += texture.bytes;
  texture.bytes = 0;
  texture.image = VK_NULL_HANDLE;
  texture.memory = VK_NULL_HANDLE;
  texture.views.clear();
  texture.initialized = false;
  texture.resolved_image = VK_NULL_HANDLE;
}

bool TextureCache::CreateImage(Texture& texture) {
  VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.flags = texture.dimension == kCube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
  info.imageType = texture.dimension == k3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  info.format = texture.format;
  info.extent = {HostSize(texture.width, texture.rscale), HostSize(texture.height, texture.rscale),
                 texture.depth};
  info.mipLevels = texture.levels;
  info.arrayLayers = texture.layers;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (!util::CreateDedicatedAllocationImage(device_, info, util::MemoryPurpose::kDeviceLocal,
                                            texture.image, texture.memory)) {
    MANTRA_WARN_ONCE("failed to create a {}x{} texture (format {})", texture.width,
                     texture.height, int32_t(texture.format));
    return false;
  }
  NoteImageMemory(device_, texture.image, texture.memory);
  VkMemoryRequirements requirements = {};
  device_->functions().vkGetImageMemoryRequirements(device_->device(), texture.image,
                                                    &requirements);
  texture.bytes = requirements.size;
  texture_bytes_ += texture.bytes;
  return true;
}

bool TextureCache::LoadFromMemory(Texture& texture, uint64_t previously_used,
                                  const xenos::xe_gpu_texture_fetch_t& fetch, Host& host) {
  using Clock = std::chrono::steady_clock;
  const auto load_start = Clock::now();
  auto step_start = load_start;
  // Adds the time since the last step to `ns`.
  const auto step = [&step_start](uint64_t& ns) {
    const auto now = Clock::now();
    ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now - step_start).count());
    step_start = now;
  };
  const FormatInfo* format_info = FormatInfo::Get(fetch.format);
  uint32_t width_minus_1, height_minus_1, depth_minus_1, base_page, mip_page, mip_min, mip_max;
  texture_util::GetSubresourcesFromFetchConstant(fetch, &width_minus_1, &height_minus_1,
                                                 &depth_minus_1, &base_page, &mip_page, &mip_min,
                                                 &mip_max);
  if (!format_info || (!base_page && !mip_page)) {
    ++stats_.failures;
    return false;
  }
  const uint32_t width = width_minus_1 + 1, height = height_minus_1 + 1;
  const uint32_t array_size = depth_minus_1 + 1;
  const uint32_t layers = texture.dimension == kCube ? 6 : 1;
  // Guest 3D tiling; stacked slices are 2D-tiled, array_slice_stride apart.
  const bool is_3d = texture.dimension == k3D && !texture.stacked;
  const uint32_t depth = texture.dimension == k3D ? array_size : 1;
  if (texture.stacked) {
    mip_max = mip_min;  // a host 3D mip chain would halve the slice count
  }
  const auto layout = texture_util::GetGuestTextureLayout(
      fetch.dimension, fetch.pitch, width, height, array_size, fetch.tiled, fetch.format,
      fetch.packed_mips, base_page != 0, mip_max);

  // Lower texture resolution: decoded BC textures start levels down (the
  // guest's own smaller mips), as far as they have them and stay at least
  // kDropMinSize.
  const Decode texture_decode = Decode(texture.decode);
  texture.drop = texture.max_drop = 0;
  if ((texture_drop_levels_ || auto_drop_) && texture_decode >= kBC1 &&
      texture_decode <= kDXT3AToR8 && mip_page) {
    uint32_t max_drop = 0;
    while (max_drop < kMaxDropLevels && mip_min + max_drop < mip_max &&
           std::max(width >> (mip_min + max_drop + 1), height >> (mip_min + max_drop + 1)) >=
               kDropMinSize) {
      ++max_drop;
    }
    const uint32_t drop = std::min(texture_drop_levels_, max_drop);
    texture.max_drop = uint8_t(max_drop);
    texture.drop = uint8_t(drop);
    if (drop) {
      mip_min += drop;
      ++stats_.halved;
    }
  }
  // Host levels are guest levels mip_min..mip_max.
  const uint32_t host_width = std::max(width >> mip_min, 1u);
  const uint32_t host_height = std::max(height >> mip_min, 1u);
  const uint32_t host_levels = mip_max - mip_min + 1;
  // Another scale, or another size (a reload at another texture resolution).
  if (texture.image && (texture.rscale != kScaleOne || texture.width != host_width ||
                        texture.height != host_height || texture.levels != host_levels ||
                        texture.depth != std::max(depth >> mip_min, 1u))) {
    RetireImage(texture);
  }
  if (!texture.image) {
    texture.rscale = kScaleOne;
    texture.width = host_width;
    texture.height = host_height;
    texture.layers = layers;
    texture.depth = std::max(depth >> mip_min, 1u);
    texture.levels = host_levels;
    if (!CreateImage(texture)) {
      texture.unsupported = true;
      ++stats_.failures;
      return false;
    }
  }

  step_start = Clock::now();
  // Watch first, then read: a racing CPU write makes the next use reload.
  const uint32_t base_address = base_page << 12;
  const uint32_t mip_address = mip_page << 12;
  const uint32_t base_length = base_page ? layout.base.level_data_extent_bytes : 0;
  const uint32_t mip_length = mip_page ? layout.mips_total_extent_bytes : 0;
  texture.base_start = base_address;
  texture.base_length = base_length;
  texture.mip_start = mip_address;
  texture.mip_length = mip_length;
  if (texture.volatile_data) {
    texture.epoch = watcher_->epoch();  // hashed per submission instead
  } else {
    texture.epoch = watcher_->WatchRange(base_address, base_length);
    watcher_->WatchRange(mip_address, mip_length);
  }
  texture.base_checked = texture.mip_checked = texture.epoch;
  step(stats_.watch_ns);
  texture.content_hash = GuestDataHash(texture);
  step(stats_.hash_ns);

  // The endian swap applies to memory words, so the whole source range is
  // swapped before untiling.
  if (uint64_t(base_address) + base_length > uint64_t(kPhysicalMask) + 1 ||
      uint64_t(mip_address) + mip_length > uint64_t(kPhysicalMask) + 1) {
    ++stats_.failures;
    return false;
  }
  const uint8_t* base_src = watcher_->Translate(base_address);
  const uint8_t* mip_src = watcher_->Translate(mip_address);
  // The base level is only read when it is resident (mip_min 0).
  const uint32_t swap_base_length = mip_min == 0 ? base_length : 0;
  swapped_base_.assign((swap_base_length + 3) & ~3u, 0);
  swapped_mips_.assign((mip_length + 3) & ~3u, 0);
  if ((base_length && !base_src) || (mip_length && !mip_src)) {
    ++stats_.failures;
    return false;
  }
  {
    // 256 KB chunks over both ranges, split among the helpers.
    constexpr uint32_t kSwapChunk = 256 << 10;
    const uint32_t base_bytes = swap_base_length & ~3u, mip_bytes = mip_length & ~3u;
    const uint32_t base_chunks = (base_bytes + kSwapChunk - 1) / kSwapChunk;
    const uint32_t mip_chunks = (mip_bytes + kSwapChunk - 1) / kSwapChunk;
    const auto endianness = fetch.endianness;
    workers_.Run(base_chunks + mip_chunks, [&](size_t i) {
      const bool base = i < base_chunks;
      const uint32_t offset = uint32_t(base ? i : i - base_chunks) * kSwapChunk;
      const uint32_t total = base ? base_bytes : mip_bytes;
      rex::graphics::texture_conversion::CopySwapBlock(
          endianness, (base ? swapped_base_.data() : swapped_mips_.data()) + offset,
          (base ? base_src : mip_src) + offset, std::min(kSwapChunk, total - offset));
    });
  }
  stats_.load_bytes += swap_base_length + mip_length;
  step(stats_.swap_ns);
  // Debug: MANTRA_LOG_TEXTURE_LOADS=<min size> logs every load of a texture
  // at least that wide or tall (e.g. 256), to time how the game streams mips
  // in (each streamed level is a new load, usually at a new address).
  static const uint32_t log_loads_min = [] {
    const char* env = std::getenv("MANTRA_LOG_TEXTURE_LOADS");
    return env ? uint32_t(std::strtoul(env, nullptr, 10)) : 0u;
  }();
  if (log_loads_min && std::max(width, height) >= log_loads_min) {
    MANTRA_INFO("texture load {:08X}/{:08X} {}x{} fmt {} mips {}..{} ({}x{} resident) {:.1f} KB{}",
                base_address, mip_address, width, height, uint32_t(fetch.format), mip_min,
                mip_max, host_width, host_height, (base_length + mip_length) / 1024.0,
                texture.initialized ? " (reload)" : "");
  }

  // Staging: every level, all layers / slices, tightly packed, 16-byte
  // aligned. Host blocks are the guest blocks, or texels for decoded formats.
  const uint32_t bw = format_info->block_width, bh = format_info->block_height;
  const uint32_t bpb = format_info->bytes_per_block();
  const uint32_t bpb_log2 = rex::log2_floor(bpb);
  const Decode decode = Decode(texture.decode);
  const bool keeps_blocks = decode == kCopy || decode == kDXT3A;
  const uint32_t hbw = keeps_blocks ? bw : 1, hbh = keeps_blocks ? bh : 1;
  const uint32_t hbpb = texture.host_bpb ? texture.host_bpb : bpb;
  const uint32_t nx = bw / hbw, ny = bh / hbh;  // host blocks per guest block
  const bool decode_signed = fetch.sign_x == xenos::TextureSign::kSigned;
  uint32_t staging_size = 0;
  uint32_t level_offsets[xenos::kTextureMaxMips + 1];
  for (uint32_t h = 0; h < host_levels; ++h) {
    level_offsets[h] = staging_size;
    const uint32_t lw = std::max(host_width >> h, 1u), lh = std::max(host_height >> h, 1u);
    const uint32_t ld = std::max(texture.depth >> h, 1u);
    staging_size += ((lw + hbw - 1) / hbw) * ((lh + hbh - 1) / hbh) * hbpb * layers * ld;
    staging_size = (staging_size + 15) & ~15u;
  }
  untiled_.assign(staging_size, 0);
  uint8_t* const untiled = untiled_.data();

  // Per level: where it comes from and goes to; then jobs of a few rows of
  // one plane each, run on the helpers when the load is large.
  struct LevelPlan {
    const std::vector<uint8_t>* source;
    uint64_t source_offset, slice_stride;
    uint32_t packed_x, packed_y, packed_z, ld;
    uint32_t blocks_x, blocks_y, host_blocks_x, host_blocks_y, pitch_blocks, slice_rows;
    uint32_t row_pitch_bytes;
    bool is_base;
    uint8_t* level_out;
  };
  LevelPlan plans[xenos::kTextureMaxMips + 1];
  VkBufferImageCopy regions[xenos::kTextureMaxMips + 1] = {};
  struct Job {
    uint32_t h, plane, y0, y1;
  };
  std::vector<Job> jobs;
  jobs.reserve(64);
  for (uint32_t h = 0; h < host_levels; ++h) {
    const uint32_t level = mip_min + h;
    const bool is_base = level == 0;
    const uint32_t stored_level =
        is_base ? 0 : std::min(level, layout.packed_level == UINT32_MAX ? level : layout.packed_level);
    const auto& level_layout = is_base ? layout.base : layout.mips[stored_level];
    LevelPlan& p = plans[h];
    p.is_base = is_base;
    p.source = is_base ? &swapped_base_ : &swapped_mips_;
    p.source_offset = is_base ? 0 : layout.mip_offsets_bytes[stored_level];
    p.slice_stride = level_layout.array_slice_stride_bytes;
    p.packed_x = p.packed_y = p.packed_z = 0;
    if (layout.packed_level != UINT32_MAX && level >= layout.packed_level) {
      texture_util::GetPackedMipOffset(width, height, depth, fetch.format, level, p.packed_x,
                                       p.packed_y, p.packed_z);
    }
    const uint32_t lw = std::max(host_width >> h, 1u), lh = std::max(host_height >> h, 1u);
    p.ld = std::max(texture.depth >> h, 1u);
    p.blocks_x = (lw + bw - 1) / bw;
    p.blocks_y = (lh + bh - 1) / bh;
    p.host_blocks_x = (lw + hbw - 1) / hbw;
    p.host_blocks_y = (lh + hbh - 1) / hbh;
    p.pitch_blocks = bpb ? level_layout.row_pitch_bytes / bpb : 0;
    p.slice_rows = level_layout.z_slice_stride_block_rows;
    p.row_pitch_bytes = level_layout.row_pitch_bytes;
    p.level_out = untiled + level_offsets[h];
    // About 32 KB of output per job.
    const uint32_t row_bytes = std::max(1u, p.host_blocks_x * hbpb * ny);
    const uint32_t rows = std::max(1u, (32u << 10) / row_bytes);
    for (uint32_t plane = 0; plane < layers * p.ld; ++plane) {
      for (uint32_t y = 0; y < p.blocks_y; y += rows) {
        jobs.push_back({h, plane, y, std::min(p.blocks_y, y + rows)});
      }
    }
    VkBufferImageCopy& r = regions[h];
    r.bufferOffset = level_offsets[h];  // + staging_offset below
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, h, 0, layers};
    r.imageExtent = {lw, lh, p.ld};
  }
  const bool stacked = texture.stacked;
  const bool tiled = fetch.tiled;
  const auto run_job = [&](size_t index) {
    const Job& job = jobs[index];
    const LevelPlan& p = plans[job.h];
    const uint32_t layer = job.plane / p.ld, z = job.plane % p.ld;
    const std::vector<uint8_t>& source = *p.source;
    const uint8_t* const src = source.data();
    const uint64_t src_size = source.size();
    const uint64_t slice = p.source_offset + uint64_t(stacked ? z : layer) * p.slice_stride;
    uint8_t* const plane_out =
        p.level_out + uint64_t(job.plane) * p.host_blocks_y * p.host_blocks_x * hbpb;
    const uint32_t sz = stacked ? 0 : z + p.packed_z;
    if (decode == kCopy && hbpb == bpb && !is_3d) {
      // Fast path: whole runs of blocks at a time.
      for (uint32_t y = job.y0; y < job.y1; ++y) {
        uint8_t* const row_out = plane_out + uint64_t(y) * p.host_blocks_x * hbpb;
        const uint32_t sy = y + p.packed_y;
        if (tiled) {
          UntileRow2D(src, src_size, slice, row_out, p.blocks_x, p.packed_x, sy, p.pitch_blocks,
                      bpb_log2);
          continue;
        }
        const uint64_t offset = slice + (uint64_t(sz) * p.slice_rows + sy) * p.row_pitch_bytes +
                                uint64_t(p.packed_x) * bpb;
        if (offset < src_size) {
          const uint64_t bytes =
              std::min<uint64_t>(uint64_t(p.blocks_x) * bpb, (src_size - offset) / bpb * bpb);
          std::memcpy(row_out, src + offset, bytes);
        }
      }
      return;
    }
    uint8_t decoded[64];
    for (uint32_t y = job.y0; y < job.y1; ++y) {
      const uint32_t sy = y + p.packed_y;
      for (uint32_t x = 0; x < p.blocks_x; ++x) {
        const uint32_t sx = x + p.packed_x;
        uint64_t offset;
        if (tiled) {
          offset = slice + (is_3d ? uint32_t(texture_util::GetTiledOffset3D(
                                        int32_t(sx), int32_t(sy), int32_t(sz), p.pitch_blocks,
                                        p.slice_rows, bpb_log2))
                                  : TiledOffset2D(sx, sy, p.pitch_blocks, bpb_log2));
        } else {
          offset = slice + (uint64_t(sz) * p.slice_rows + uint64_t(sy)) * p.row_pitch_bytes +
                   uint64_t(sx) * bpb;
        }
        if (offset + bpb > src_size) {
          continue;
        }
        const uint8_t* block = src + offset;
        if (decode == kCopy) {
          std::memcpy(plane_out + (uint64_t(y) * p.host_blocks_x + x) * hbpb, block, bpb);
          continue;
        }
        DecodeBlock(decode, decode_signed, block, decoded, nx);
        // Clip the decoded texels to the level (partial edge blocks).
        const uint32_t count = std::min(nx, p.host_blocks_x - x * nx);
        for (uint32_t dy = 0; dy < ny && y * ny + dy < p.host_blocks_y; ++dy) {
          std::memcpy(plane_out + (uint64_t(y * ny + dy) * p.host_blocks_x + x * nx) * hbpb,
                      decoded + dy * nx * hbpb, count * hbpb);
        }
      }
    }
  };
  // Small loads stay on this thread (waking the helpers costs more).
  if (staging_size >= (64u << 10)) {
    workers_.Run(jobs.size(), run_job);
  } else {
    for (size_t i = 0; i < jobs.size(); ++i) run_job(i);
  }
  step(stats_.untile_ns);
  // Staging last: allocating it may begin a submission, which waits for the
  // GPU to free that frame's resources (timed apart: not load work).
  VkBuffer staging_buffer;
  VkDeviceSize staging_offset;
  uint8_t* staging = host.AllocateStaging(staging_size, staging_buffer, staging_offset);
  if (!staging) {
    ++stats_.failures;
    return false;
  }
  step(stats_.staging_wait_ns);
  for (uint32_t h = 0; h < host_levels; ++h) regions[h].bufferOffset += staging_offset;
  std::memcpy(staging, untiled, staging_size);
  step(stats_.untile_ns);

  // Debug: MANTRA_TEXTURE_DUMP_DIR gets level 0 of 8-bit textures (PGM)
  // every 60th load of each address.
  if (const char* dump_dir = std::getenv("MANTRA_TEXTURE_DUMP_DIR");
      dump_dir && texture.format == VK_FORMAT_R8_UNORM && host_levels &&
      (texture.dump_counter++ % 60) == 0) {
    for (uint32_t h = 0; h < host_levels; ++h) {
      const uint32_t lw = std::max(host_width >> h, 1u), lh = std::max(host_height >> h, 1u);
      const std::string path = fmt::format("{}/tex_{:08X}_{:05}_m{}.pgm", dump_dir, base_address,
                                           texture.dump_counter - 1, mip_min + h);
      if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
        std::fprintf(file, "P5\n%u %u\n255\n", lw, lh);
        std::fwrite(untiled + level_offsets[h], 1, size_t(lw) * lh, file);
        std::fclose(file);
      }
    }
  }
  // Debug: and the raw level 0 blocks of BC1 textures, once per address.
  if (const char* dump_dir = std::getenv("MANTRA_TEXTURE_DUMP_DIR");
      dump_dir && host_levels &&
      (texture.format == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ||
       texture.format == VK_FORMAT_BC1_RGBA_SRGB_BLOCK) &&
      texture.dump_counter++ == 0) {
    const std::string path =
        fmt::format("{}/tex_{:08X}_{}x{}_{}.bc1", dump_dir, base_address, host_width, host_height,
                    texture.format == VK_FORMAT_BC1_RGBA_SRGB_BLOCK ? "srgb" : "unorm");
    if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
      std::fwrite(untiled + level_offsets[0], 1,
                  size_t((host_width + 3) / 4) * ((host_height + 3) / 4) * 8, file);
      std::fclose(file);
    }
  }

  // Not bound yet in this submission: nothing in it samples the old
  // contents, so the upload can go ahead of all its commands, leaving the
  // open render pass alone (on a tiler a pass break stores and reloads every
  // attachment). A texture already bound reloads in order, between passes.
  // Debug: MANTRA_EARLY_UPLOADS=0 records every upload in order.
  static const bool early_uploads = [] {
    const char* value = std::getenv("MANTRA_EARLY_UPLOADS");
    return !value || *value != '0';
  }();
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  if (early_uploads && previously_used != host.CurrentSubmission()) {
    cmd = host.BeginUploadCommands();
    stats_.early_loads += cmd != VK_NULL_HANDLE;
  }
  if (!cmd) cmd = host.BeginTransferCommands();
  if (!cmd) {
    ++stats_.failures;
    return false;
  }
  const auto& dfn = device_->functions();
  VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.srcAccessMask = texture.initialized ? VK_ACCESS_SHADER_READ_BIT : 0;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = texture.image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, texture.levels, 0, texture.layers};
  dfn.vkCmdPipelineBarrier(cmd,
                           texture.initialized ? kShaderStages : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  dfn.vkCmdCopyBufferToImage(cmd, staging_buffer, texture.image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             std::min(host_levels, texture.levels), regions);
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  dfn.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, kShaderStages, 0, 0, nullptr, 0,
                           nullptr, 1, &barrier);
  texture.initialized = true;
  texture.resolved_image = VK_NULL_HANDLE;
  ++stats_.loads;
  stats_.load_ns += uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - load_start).count());
  return true;
}

// --- Resolved surfaces ----------------------------------------------------------

void TextureCache::NoteResolve(uint32_t address, uint32_t length) {
  ResolveRecord& record = resolves_[address & kPhysicalMask];
  record.length = std::max(length, 1u);
  // Watching makes a later CPU write (the memory being reused for something
  // else) visible; the resolve itself doesn't touch guest memory.
  record.epoch = watcher_->WatchRange(address & kPhysicalMask, record.length);
  record.checked = record.epoch;
}

bool TextureCache::ResolvedValid(uint32_t address) {
  auto it = resolves_.find(address);
  if (it == resolves_.end()) {
    return false;
  }
  ResolveRecord& record = it->second;
  if (!watcher_->RangeUnchanged(address, record.length, record.epoch, record.checked)) {
    resolves_.erase(it);
    return false;
  }
  return resolved_->Find(address) != nullptr;
}

bool TextureCache::CopyFromResolved(Texture& texture, const xenos::xe_gpu_texture_fetch_t& fetch,
                                    uint32_t address, Host& host, ResolvedSurface*& direct) {
  direct = nullptr;
  ResolvedSurface* surface = resolved_->Find(address);
  if (!surface || !surface->write_count || !cmd_copy_image_ ||
      (texture.dimension == k3D && !texture.stacked)) {
    return false;
  }
  if (surface->depth) {
    // Depth resolves hold decoded depth (R32F), like the 24:8 decoders.
    if ((texture.decode != kDepthUnorm && texture.decode != kDepthFloat) || texture.stacked) {
      return false;
    }
  } else {
    if (texture.decode != kCopy) {
      return false;
    }
    // Only plain reinterpretations of the resolved texels (same block size).
    const FormatInfo* texture_info = FormatInfo::Get(fetch.format);
    const FormatInfo* surface_info =
        FormatInfo::Get(rex::graphics::ColorFormatToTextureFormat(surface->format));
    if (!texture_info || !surface_info || texture_info->block_width != 1 ||
        texture_info->bytes_per_block() != surface_info->bytes_per_block()) {
      return false;
    }
  }
  uint32_t width_minus_1, height_minus_1, depth_minus_1;
  texture_util::GetSubresourcesFromFetchConstant(fetch, &width_minus_1, &height_minus_1,
                                                 &depth_minus_1, nullptr, nullptr, nullptr,
                                                 nullptr);
  // Same format (or its sRGB view) and size: sample the surface itself
  // (normalized coordinates need the exact size). Saves a full-surface copy
  // per resolve.
  // Debug: MANTRA_RESOLVE_COPY=1 always copies.
  static const bool always_copy = std::getenv("MANTRA_RESOLVE_COPY") != nullptr;
  if (!always_copy && texture.dimension == k2D && !texture.stacked &&
      (surface->image.format == texture.format ||
       (surface->srgb_views && texture.format == VK_FORMAT_R8G8B8A8_SRGB)) &&
      surface->image.width == width_minus_1 + 1 &&
      surface->image.height == height_minus_1 + 1) {
    const bool readable = surface->image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                          !(surface->image.access & ~VK_ACCESS_SHADER_READ_BIT);
    if (!readable) {
      // A barrier can't go inside a render pass: this ends the current one.
      VkCommandBuffer cmd = host.BeginTransferCommands();
      if (!cmd) {
        return false;
      }
      TransitionImage(device_, cmd, surface->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      kShaderStages, VK_ACCESS_SHADER_READ_BIT);
    }
    direct = surface;
    return true;
  }
  if (texture.resolved_image == surface->image.image &&
      texture.resolved_writes == surface->write_count) {
    return true;
  }
  // Stacked slices sit array_slice_stride apart in the resolved surface's rows.
  uint32_t slice_rows = 0;
  if (texture.stacked) {
    const auto layout = texture_util::GetGuestTextureLayout(
        fetch.dimension, fetch.pitch, width_minus_1 + 1, height_minus_1 + 1, depth_minus_1 + 1,
        fetch.tiled, fetch.format, fetch.packed_mips, true, 0);
    if (!layout.base.row_pitch_bytes) {
      return false;
    }
    slice_rows = layout.base.array_slice_stride_bytes / layout.base.row_pitch_bytes;
    if (!slice_rows || slice_rows * depth_minus_1 >= surface->image.height) {
      MANTRA_WARN_ONCE("stacked texture {:08X}: {} slices of {} rows don't fit the {}-row resolve",
                       address, depth_minus_1 + 1, slice_rows, surface->image.height);
      return false;
    }
  }
  if (texture.image && texture.rscale != surface->image.rscale) {
    RetireImage(texture);
  }
  if (!texture.image) {
    texture.rscale = surface->image.rscale;
    texture.width = width_minus_1 + 1;
    texture.height = height_minus_1 + 1;
    texture.depth = texture.stacked ? depth_minus_1 + 1 : 1;
    texture.layers = texture.dimension == kCube ? 6 : 1;
    texture.levels = 1;
    if (!CreateImage(texture)) {
      texture.unsupported = true;
      ++stats_.failures;
      return false;
    }
  }
  VkCommandBuffer cmd = host.BeginTransferCommands();
  if (!cmd) {
    return false;
  }
  const auto& dfn = device_->functions();
  TransitionImage(device_, cmd, surface->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.srcAccessMask = texture.initialized ? VK_ACCESS_SHADER_READ_BIT : 0;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = texture.image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, texture.levels, 0, texture.layers};
  dfn.vkCmdPipelineBarrier(cmd,
                           texture.initialized ? kShaderStages : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  VkImageCopy regions[64] = {};
  const uint32_t region_count = texture.stacked ? std::min(texture.depth, 64u) : 1;
  for (uint32_t z = 0; z < region_count; ++z) {
    VkImageCopy& region = regions[z];
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const uint32_t s = texture.rscale;
    const uint32_t src_y = HostCoord(z * slice_rows, s);
    region.srcOffset = {0, int32_t(src_y), 0};
    region.dstOffset = {0, 0, int32_t(z)};
    region.extent = {std::min(HostSize(texture.width, s), surface->image.host_width),
                     std::min(HostSize(texture.height, s), surface->image.host_height - src_y), 1};
  }
  ++stats_.resolved_copies;
  {
    // Debug log: which resolves are copied, not sampled in place, and why (rate-limited).
    static std::unordered_map<uint32_t, uint32_t> copies_logged;
    if ((copies_logged[address]++ % 1000) == 0) {
      MANTRA_DEBUG("resolve copy {:08X}: surface fmt {} {}x{} (host {}x{}){}, texture fmt {} {}x{}x{} "
                   "dim {}{} ({} copies)",
                   address, uint32_t(surface->image.format), surface->image.width,
                   surface->image.height, surface->image.host_width, surface->image.host_height,
                   surface->depth ? " depth" : "", uint32_t(texture.format), texture.width,
                   texture.height, texture.depth, uint32_t(texture.dimension),
                   texture.stacked ? " stacked" : "", copies_logged[address]);
    }
  }
  cmd_copy_image_(cmd, surface->image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, region_count, regions);
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  dfn.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, kShaderStages, 0, 0, nullptr, 0,
                           nullptr, 1, &barrier);
  texture.initialized = true;
  texture.resolved_image = surface->image.image;
  texture.resolved_writes = surface->write_count;
  return true;
}

// --- Views and samplers ---------------------------------------------------------

VkImageView TextureCache::GetSurfaceView(ResolvedSurface& surface, const Texture& texture,
                                         uint32_t swizzle) {
  // Packed swizzle plus the channel mapping it's resolved through.
  uint32_t key = swizzle & 0xFFF;
  for (uint32_t i = 0; i < 4; ++i) key |= uint32_t(texture.channels[i] & 7) << (12 + i * 3);
  key |= uint32_t(texture.component_count & 7) << 24;
  key |= uint32_t(texture.format != surface.image.format) << 27;  // the sRGB view
  if (auto it = surface.sample_views.find(key); it != surface.sample_views.end()) {
    return it->second;
  }
  VkImageViewCreateInfo info = ViewInfo(texture, surface.image.image, swizzle);
  info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageView view = VK_NULL_HANDLE;
  if (device_->functions().vkCreateImageView(device_->device(), &info, nullptr, &view) !=
      VK_SUCCESS) {
    ++stats_.failures;
    return VK_NULL_HANDLE;
  }
  surface.sample_views.emplace(key, view);
  return view;
}

VkImageView TextureCache::GetView(Texture& texture, uint32_t swizzle) {
  if (auto it = texture.views.find(swizzle); it != texture.views.end()) {
    return it->second;
  }
  const VkImageViewCreateInfo info = ViewInfo(texture, texture.image, swizzle);
  VkImageView view = VK_NULL_HANDLE;
  if (device_->functions().vkCreateImageView(device_->device(), &info, nullptr, &view) !=
      VK_SUCCESS) {
    ++stats_.failures;
    return VK_NULL_HANDLE;
  }
  texture.views.emplace(swizzle, view);
  return view;
}

VkImageViewCreateInfo TextureCache::ViewInfo(const Texture& texture, VkImage image,
                                             uint32_t swizzle) const {
  VkImageViewCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = image;
  info.viewType = texture.dimension == kCube ? VK_IMAGE_VIEW_TYPE_CUBE
                  : texture.dimension == k3D ? VK_IMAGE_VIEW_TYPE_3D
                                             : VK_IMAGE_VIEW_TYPE_2D;
  info.format = texture.format;
  info.components.r = SwizzleComponent(swizzle & 7, texture.channels, texture.component_count);
  info.components.g =
      SwizzleComponent((swizzle >> 3) & 7, texture.channels, texture.component_count);
  info.components.b =
      SwizzleComponent((swizzle >> 6) & 7, texture.channels, texture.component_count);
  info.components.a =
      SwizzleComponent((swizzle >> 9) & 7, texture.channels, texture.component_count);
  info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, texture.levels, 0, texture.layers};
  return info;
}

VkSampler TextureCache::GetSampler(const xenos::xe_gpu_texture_fetch_t& fetch) {
  using TF = xenos::TextureFilter;
  const uint64_t key = uint64_t(fetch.clamp_x) | (uint64_t(fetch.clamp_y) << 3) |
                       (uint64_t(fetch.clamp_z) << 6) | (uint64_t(fetch.mag_filter) << 9) |
                       (uint64_t(fetch.min_filter) << 11) | (uint64_t(fetch.mip_filter) << 13) |
                       (uint64_t(fetch.aniso_filter) << 15) |
                       (uint64_t(fetch.border_color) << 18) |
                       (uint64_t(uint32_t(fetch.lod_bias) & 0x3FF) << 20);
  if (auto it = samplers_.find(key); it != samplers_.end()) {
    return it->second;
  }
  const auto& props = device_->properties();
  VkSamplerCreateInfo info = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  info.magFilter = fetch.mag_filter == TF::kLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  info.minFilter = fetch.min_filter == TF::kLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  info.mipmapMode = fetch.mip_filter == TF::kLinear ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                                                    : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info.addressModeU = AddressMode(fetch.clamp_x, props.samplerMirrorClampToEdge);
  info.addressModeV = AddressMode(fetch.clamp_y, props.samplerMirrorClampToEdge);
  info.addressModeW = AddressMode(fetch.clamp_z, props.samplerMirrorClampToEdge);
  info.mipLodBias = float(fetch.lod_bias) / 32.0f;
  const uint32_t aniso = uint32_t(fetch.aniso_filter);
  float anisotropy = aniso >= uint32_t(xenos::AnisoFilter::kMax_2_1) &&
                            aniso <= uint32_t(xenos::AnisoFilter::kMax_16_1)
                        ? float(1u << (aniso - 1))
                        : 1.0f;
  // MANTRA_ANISOTROPY=N (launcher: Texture filtering): N for every filtered,
  // mipmapped sampler instead of the game's own (1 = off).
  static const float anisotropy_override = [] {
    const char* v = std::getenv("MANTRA_ANISOTROPY");
    return v && *v ? std::clamp(float(std::atof(v)), 0.0f, 16.0f) : 0.0f;
  }();
  if (anisotropy_override >= 1.0f && fetch.min_filter == TF::kLinear &&
      fetch.mip_filter != TF::kBaseMap) {
    anisotropy = anisotropy_override;
  }
  if (props.samplerAnisotropy && anisotropy > 1.0f) {
    info.anisotropyEnable = VK_TRUE;
    info.maxAnisotropy = std::min(anisotropy, props.maxSamplerAnisotropy);
  }
  info.minLod = 0.0f;
  // Debug: MANTRA_TEXTURE_BASE_ONLY=1 samples only the base level (mip A/B).
  static const bool base_only = [] {
    const char* v = std::getenv("MANTRA_TEXTURE_BASE_ONLY");
    return v && *v && *v != '0';
  }();
  info.maxLod =
      (base_only || fetch.mip_filter == TF::kBaseMap) ? 0.25f : VK_LOD_CLAMP_NONE;
  info.borderColor = fetch.border_color == xenos::BorderColor::k_ABGR_White
                         ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                         : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  VkSampler sampler = VK_NULL_HANDLE;
  if (device_->functions().vkCreateSampler(device_->device(), &info, nullptr, &sampler) !=
      VK_SUCCESS) {
    ++stats_.failures;
    return VK_NULL_HANDLE;
  }
  samplers_.emplace(key, sampler);
  return sampler;
}

}  // namespace mantra
