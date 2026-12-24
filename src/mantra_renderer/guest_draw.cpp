// Guest draws: the translated shaders from the shader cache, a pipeline built
// from the guest registers (draw_pipelines.cpp), dynamic rendering into the
// host render targets, and vertex/index data from the buffer cache
// (buffer_cache.cpp), or copied into the upload ring when it can't be cached.
//
// Interim simplifications (later Phase 1 steps):
//   - textures are the white placeholders;
//   - EDRAM aliasing between render targets is not modeled;
//   - gamma render targets store the shader output unconverted.
#include "mantra_log.h"
#include "native_command_processor.h"
#include "movie_frame.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

#include <rex/graphics/format/ucode.h>
#include <rex/math.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/system/xmemory.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/util.h>

namespace rex::graphics::native {

namespace {

using mantra::shader_cache::DeclUsage;

constexpr uint32_t kGuestPhysicalMemoryMask = 0x1FFFFFFF;
// Largest per-draw vertex copy into the ring, for data the buffer cache can't
// hold; bigger draws are skipped.
constexpr uint32_t kMaxVertexUpload = 16u << 20;

VkFormat VertexAttributeFormat(const MantraShader::VertexInput& in, bool& packed_normal) {
  using F = xenos::VertexFormat;
  const bool s = in.is_signed;
  if (in.is_uint) {
    // XenosRecomp declares NORMAL/TANGENT/BINORMAL/BLENDINDICES as uint4 and
    // reinterprets them in the shader (asfloat, or the packed 11:11:10 decode).
    switch (in.format) {
      case F::k_8_8_8_8: return s ? VK_FORMAT_R8G8B8A8_SINT : VK_FORMAT_R8G8B8A8_UINT;
      case F::k_2_10_10_10:
        return s ? VK_FORMAT_A2B10G10R10_SINT_PACK32 : VK_FORMAT_A2B10G10R10_UINT_PACK32;
      case F::k_10_11_11:
      case F::k_11_11_10: packed_normal = true; return VK_FORMAT_R32_UINT;
      case F::k_16_16:
      case F::k_16_16_FLOAT: return s ? VK_FORMAT_R16G16_SINT : VK_FORMAT_R16G16_UINT;
      case F::k_16_16_16_16:
      case F::k_16_16_16_16_FLOAT:
        return s ? VK_FORMAT_R16G16B16A16_SINT : VK_FORMAT_R16G16B16A16_UINT;
      case F::k_32:
      case F::k_32_FLOAT: return VK_FORMAT_R32_UINT;
      case F::k_32_32:
      case F::k_32_32_FLOAT: return VK_FORMAT_R32G32_UINT;
      case F::k_32_32_32_FLOAT: return VK_FORMAT_R32G32B32_UINT;
      case F::k_32_32_32_32:
      case F::k_32_32_32_32_FLOAT: return VK_FORMAT_R32G32B32A32_UINT;
      default: return VK_FORMAT_UNDEFINED;
    }
  }
  const bool n = in.normalized;
  switch (in.format) {
    case F::k_8_8_8_8:
      return n ? (s ? VK_FORMAT_R8G8B8A8_SNORM : VK_FORMAT_R8G8B8A8_UNORM)
               : (s ? VK_FORMAT_R8G8B8A8_SSCALED : VK_FORMAT_R8G8B8A8_USCALED);
    case F::k_2_10_10_10:
      return n ? (s ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : VK_FORMAT_A2B10G10R10_UNORM_PACK32)
               : (s ? VK_FORMAT_A2B10G10R10_SSCALED_PACK32
                    : VK_FORMAT_A2B10G10R10_USCALED_PACK32);
    case F::k_16_16:
      return n ? (s ? VK_FORMAT_R16G16_SNORM : VK_FORMAT_R16G16_UNORM)
               : (s ? VK_FORMAT_R16G16_SSCALED : VK_FORMAT_R16G16_USCALED);
    case F::k_16_16_16_16:
      return n ? (s ? VK_FORMAT_R16G16B16A16_SNORM : VK_FORMAT_R16G16B16A16_UNORM)
               : (s ? VK_FORMAT_R16G16B16A16_SSCALED : VK_FORMAT_R16G16B16A16_USCALED);
    case F::k_16_16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case F::k_16_16_16_16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case F::k_32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case F::k_32_32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case F::k_32_32_32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
    case F::k_32_32_32_32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    // 32-bit integers and 10:11:11 into a float input have no fixed-function
    // equivalent.
    default: return VK_FORMAT_UNDEFINED;
  }
}

// Dwords one element of `format` occupies, or 0 if DecodeVertexElement can't
// decode it.
uint32_t VertexElementWords(xenos::VertexFormat format) {
  using F = xenos::VertexFormat;
  switch (format) {
    case F::k_8_8_8_8:
    case F::k_2_10_10_10:
    case F::k_10_11_11:
    case F::k_11_11_10:
    case F::k_16_16:
    case F::k_16_16_FLOAT:
    case F::k_32_FLOAT: return 1;
    case F::k_16_16_16_16:
    case F::k_16_16_16_16_FLOAT:
    case F::k_32_32_FLOAT: return 2;
    case F::k_32_32_32_FLOAT: return 3;
    case F::k_32_32_32_32_FLOAT: return 4;
    default: return 0;
  }
}

// One vertex element (endian-swapped dwords) to float4, as the vfetch would
// return it: signedness, normalization and exp_adjust applied; components
// the format lacks are 0 (Y, Z) and 1 (W).
void DecodeVertexElement(const MantraShader::VertexInput& in, const uint32_t* w, float* o) {
  using F = xenos::VertexFormat;
  o[0] = o[1] = o[2] = 0.0f;
  o[3] = 1.0f;
  auto fixed = [&](uint32_t bits, uint32_t width) {
    if (in.is_signed) {
      const float v = float(int32_t(bits << (32 - width)) >> (32 - width));
      return in.normalized ? std::max(v / float((1u << (width - 1)) - 1), -1.0f) : v;
    }
    return in.normalized ? float(bits) / float((uint64_t(1) << width) - 1) : float(bits);
  };
  auto packed = [&](const uint32_t* widths, uint32_t count) {
    uint32_t shift = 0;
    for (uint32_t c = 0; c < count; ++c) {
      o[c] = fixed((w[0] >> shift) & uint32_t((uint64_t(1) << widths[c]) - 1), widths[c]);
      shift += widths[c];
    }
  };
  switch (in.format) {
    case F::k_8_8_8_8: {
      static constexpr uint32_t kWidths[] = {8, 8, 8, 8};
      packed(kWidths, 4);
    } break;
    case F::k_2_10_10_10: {
      static constexpr uint32_t kWidths[] = {10, 10, 10, 2};
      packed(kWidths, 4);
    } break;
    case F::k_10_11_11: {
      static constexpr uint32_t kWidths[] = {11, 11, 10};
      packed(kWidths, 3);
    } break;
    case F::k_11_11_10: {
      static constexpr uint32_t kWidths[] = {10, 11, 11};
      packed(kWidths, 3);
    } break;
    case F::k_16_16:
    case F::k_16_16_16_16:
      for (uint32_t c = 0; c < (in.format == F::k_16_16 ? 2u : 4u); ++c) {
        o[c] = fixed((w[c >> 1] >> ((c & 1) * 16)) & 0xFFFF, 16);
      }
      break;
    case F::k_16_16_FLOAT:
    case F::k_16_16_16_16_FLOAT:
      for (uint32_t c = 0; c < (in.format == F::k_16_16_FLOAT ? 2u : 4u); ++c) {
        o[c] = rex::xenos_half_to_float(uint16_t(w[c >> 1] >> ((c & 1) * 16)));
      }
      break;
    case F::k_32_FLOAT:
    case F::k_32_32_FLOAT:
    case F::k_32_32_32_FLOAT:
    case F::k_32_32_32_32_FLOAT:
      std::memcpy(o, w, VertexElementWords(in.format) * 4);
      break;
    default: break;
  }
  if (in.exp_adjust) {
    // 2^exp_adjust (exp_adjust is -32..31), without ldexp per element.
    const float scale = std::bit_cast<float>(uint32_t(127 + in.exp_adjust) << 23);
    for (uint32_t c = 0; c < 4; ++c) o[c] *= scale;
  }
}

VkBlendFactor BlendFactor(xenos::BlendFactor f) {
  using B = xenos::BlendFactor;
  switch (f) {
    case B::kZero: return VK_BLEND_FACTOR_ZERO;
    case B::kOne: return VK_BLEND_FACTOR_ONE;
    case B::kSrcColor: return VK_BLEND_FACTOR_SRC_COLOR;
    case B::kOneMinusSrcColor: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case B::kSrcAlpha: return VK_BLEND_FACTOR_SRC_ALPHA;
    case B::kOneMinusSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case B::kDstColor: return VK_BLEND_FACTOR_DST_COLOR;
    case B::kOneMinusDstColor: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case B::kDstAlpha: return VK_BLEND_FACTOR_DST_ALPHA;
    case B::kOneMinusDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case B::kConstantColor: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case B::kOneMinusConstantColor: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case B::kConstantAlpha: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case B::kOneMinusConstantAlpha: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    case B::kSrcAlphaSaturate: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
  }
  return VK_BLEND_FACTOR_ONE;
}

VkBlendOp BlendOp(xenos::BlendOp op) {
  switch (op) {
    case xenos::BlendOp::kAdd: return VK_BLEND_OP_ADD;
    case xenos::BlendOp::kSubtract: return VK_BLEND_OP_SUBTRACT;
    case xenos::BlendOp::kMin: return VK_BLEND_OP_MIN;
    case xenos::BlendOp::kMax: return VK_BLEND_OP_MAX;
    case xenos::BlendOp::kRevSubtract: return VK_BLEND_OP_REVERSE_SUBTRACT;
  }
  return VK_BLEND_OP_ADD;
}

VkSampleCountFlagBits SampleCount(xenos::MsaaSamples msaa) {
  if (!mantra::RenderTargetPool::Msaa()) return VK_SAMPLE_COUNT_1_BIT;  // MANTRA_MSAA=0
  switch (msaa) {
    case xenos::MsaaSamples::k2X: return VK_SAMPLE_COUNT_2_BIT;
    case xenos::MsaaSamples::k4X: return VK_SAMPLE_COUNT_4_BIT;
    default: return VK_SAMPLE_COUNT_1_BIT;
  }
}

bool IsBlendable(VkFormat format) {
  return format != VK_FORMAT_R32_SFLOAT && format != VK_FORMAT_R32G32_SFLOAT;
}

}  // namespace

// --- Vertex inputs ---------------------------------------------------------------

namespace {
// Adds the scope's wall time to a nanosecond counter (the hitch line's draw
// phases).
struct PhaseNs {
  uint64_t& acc;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  ~PhaseNs() {
    acc += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count());
  }
};
}  // namespace

namespace {
// The remap that makes a fetch read with `container` (as the translation
// does) return what one with the runtime swizzle `runtime` writes: component
// c the container reads for destination i takes the runtime's source for i.
// 0 when they agree.
uint32_t InputRemap(uint32_t container, uint32_t runtime) {
  uint32_t source[4] = {0, 1, 2, 3};
  bool set[4] = {};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t c = (container >> (i * 3)) & 7, r = (runtime >> (i * 3)) & 7;
    // 0..3 = xyzw, 4 = 0, 5 = 1, 6/7 = not written.
    if (c > 3 || set[c]) continue;
    // Written by the translation but not by the runtime fetch (the driver
    // narrowed it to the declaration's components): the register keeps its
    // initial 0 there, not the attribute's default (w = 1).
    source[c] = r > 5 ? 4 : r;
    set[c] = true;
  }
  const uint32_t remap = source[0] | source[1] << 3 | source[2] << 6 | source[3] << 9;
  return remap == 0x688 ? 0 : remap;
}
}  // namespace

void MantraShader::DecodeVertexInputs(std::span<const uint32_t> packed_elements,
                                      std::span<const uint32_t> container_swizzles,
                                      bool container_formats) {
  vertex_inputs.clear();
  const uint32_t* code = ucode_dwords();
  const size_t dword_count = ucode_dword_count();
  const size_t instruction_count = dword_count / 3;

  // Which instruction slots are fetches, from the exec clauses' sequences.
  std::vector<uint8_t> is_fetch(instruction_count, 0);
  size_t first_instruction = instruction_count;
  for (size_t cf = 0; cf < first_instruction && cf * 3 + 2 < dword_count; ++cf) {
    ucode::ControlFlowInstruction pair[2];
    ucode::UnpackControlFlowInstructions(&code[cf * 3], pair);
    for (const auto& instr : pair) {
      switch (instr.opcode()) {
        case ucode::ControlFlowOpcode::kExec:
        case ucode::ControlFlowOpcode::kExecEnd:
        case ucode::ControlFlowOpcode::kCondExec:
        case ucode::ControlFlowOpcode::kCondExecEnd:
        case ucode::ControlFlowOpcode::kCondExecPred:
        case ucode::ControlFlowOpcode::kCondExecPredEnd:
        case ucode::ControlFlowOpcode::kCondExecPredClean:
        case ucode::ControlFlowOpcode::kCondExecPredCleanEnd: {
          const auto& exec = instr.exec;
          if (!exec.count()) {
            break;
          }
          first_instruction = std::min<size_t>(first_instruction, exec.address());
          for (uint32_t i = 0; i < exec.count(); ++i) {
            const size_t address = size_t(exec.address()) + i;
            if (address < instruction_count) {
              is_fetch[address] = (exec.sequence() >> (i * 2)) & 1;
            }
          }
          break;
        }
        default:
          break;
      }
    }
  }
  auto vertex_fetch_at = [&](size_t address, ucode::VertexFetchInstruction& out) {
    if (address >= instruction_count || !is_fetch[address]) {
      return false;
    }
    std::memcpy(&out, &code[address * 3], sizeof(out));
    return out.opcode() == ucode::FetchOpcode::kVertexFetch;
  };

  // Debug summary of every vertex fetch (logged by the draw trace).
  vfetch_debug.clear();
  for (size_t a = first_instruction; a < instruction_count; ++a) {
    ucode::VertexFetchInstruction f;
    if (vertex_fetch_at(a, f)) {
      vfetch_debug += fmt::format(" a{}:r{}/o{}/f{}/s{}{}", a, f.dest(), f.offset(),
                                  uint32_t(f.data_format()),
                                  f.is_mini_fetch() ? 0u : f.stride(),
                                  f.is_mini_fetch() ? "m" : "");
      if (f.exp_adjust()) vfetch_debug += fmt::format("/x{}", f.exp_adjust());
    }
  }
  for (size_t element_index = 0; element_index < packed_elements.size(); ++element_index) {
    const auto element =
        mantra::shader_cache::VertexElement::Unpack(packed_elements[element_index]);
    vfetch_debug += fmt::format(" | loc{}:a{}/r{}", element.location, element.address,
                                element.dest);
    VertexInput in;
    in.location = element.location;
    in.usage = element.usage;
    in.is_uint = element.is_uint;
    // The driver may reorder the fetches: find the element's by the register
    // it writes when the one at its container address writes another. Two
    // fetches can fill one register (e.g. r2.xy texture UV, r2.zw lightmap
    // UV), so the components written (v7 container swizzles) must match too:
    // exactly if possible, else overlapping (the driver can narrow a fetch to
    // the declaration's components).
    auto written = [](uint32_t swizzle) {
      uint32_t mask = 0;
      for (uint32_t i = 0; i < 4; ++i) mask |= (((swizzle >> (3 * i)) & 7) != 7) << i;
      return mask;
    };
    const uint32_t want =
        element_index < container_swizzles.size() ? written(container_swizzles[element_index]) : 0;
    auto fits = [&](const ucode::VertexFetchInstruction& f, bool exact) {
      if (f.is_dest_relative() || f.dest() != element.dest) return false;
      if (!want) return true;
      const uint32_t have = written(f.dest_swizzle());
      return exact ? have == want : (have & want) != 0;
    };
    size_t address = element.address;
    ucode::VertexFetchInstruction fetch;
    if (!vertex_fetch_at(address, fetch) || !fits(fetch, true)) {
      bool found = false;
      for (int exact = 1; exact >= 0 && !found; --exact) {
        for (size_t a = first_instruction; a < instruction_count; ++a) {
          ucode::VertexFetchInstruction candidate;
          if (vertex_fetch_at(a, candidate) && fits(candidate, exact == 1)) {
            address = a;
            found = true;
            break;
          }
        }
      }
      // Else (no fetch writes the register any more) the one at the address.
    }
    if (vertex_fetch_at(address, fetch)) {
      // A mini fetch takes the fetch constant and stride of the previous
      // full fetch.
      ucode::VertexFetchInstruction full = fetch;
      bool have_full = !fetch.is_mini_fetch();
      for (size_t a = address; !have_full && a-- > 0;) {
        ucode::VertexFetchInstruction candidate;
        if (vertex_fetch_at(a, candidate) && !candidate.is_mini_fetch()) {
          full = candidate;
          have_full = true;
        }
      }
      if (have_full) {
        in.valid = true;
        in.fetch_constant = full.fetch_constant_index();
        in.stride_words = full.stride();
        in.offset_words = fetch.offset();
        in.format = fetch.data_format();
        in.is_signed = fetch.is_signed();
        in.normalized = fetch.is_normalized();
        in.exp_adjust = fetch.exp_adjust();
        if (element_index < container_swizzles.size()) {
          const uint32_t container = container_swizzles[element_index];
          in.remap = InputRemap(container & 0xFFF, fetch.dest_swizzle());
          if (container_formats) {
            in.container_packed =
                (container & mantra::shader_cache::kSwizzlePackedFormat) ? 1 : 0;
          }
        }
      }
    }
    vertex_inputs.push_back(in);
  }
}

// --- Textures ---------------------------------------------------------------------

// Debug: MANTRA_DEBUG_NULL_SLOTS="<ps hash>:<slot>,..." binds the placeholder
// (transparent black) instead of that pixel shader's texture in that fetch
// slot; "*" as the hash matches every pixel shader. For isolating which input
// of a shader causes a wrong colour.
static bool DebugNullSlot(const MantraShader* ps, uint32_t slot) {
  static const std::vector<std::pair<uint64_t, uint32_t>> rules = [] {
    std::vector<std::pair<uint64_t, uint32_t>> out;
    const char* env = std::getenv("MANTRA_DEBUG_NULL_SLOTS");
    for (const char* p = env; p && *p;) {
      const char* colon = std::strchr(p, ':');
      if (!colon) break;
      const uint64_t hash = *p == '*' ? 0 : std::strtoull(p, nullptr, 16);
      out.emplace_back(hash, uint32_t(std::strtoul(colon + 1, nullptr, 10)));
      p = std::strchr(colon, ',');
      p = p ? p + 1 : nullptr;
    }
    return out;
  }();
  if (rules.empty() || !ps || !ps->cache_entry) return false;
  for (const auto& [hash, s] : rules) {
    if (s == slot && (hash == 0 || hash == ps->cache_entry->exact_hash)) return true;
  }
  return false;
}

void NativeCommandProcessor::PrepareTextures(const MantraShader* vs, const MantraShader* ps,
                                             mantra::Scale draw_rscale, TextureBindings& out) {
  std::memset(&out, 0, sizeof(out));
  draw_textures_ = 0;
  draw_max_texture_ = 0;
  draw_texture_base_ = 0;
  draw_resolved_texture_ = false;
  uint32_t mask = 0;
  if (vs && vs->cache_entry) mask |= vs->cache_entry->texture_slot_mask;
  if (ps && ps->cache_entry) mask |= ps->cache_entry->texture_slot_mask;
  const RegisterFile& regs = *register_file_;
  // The upscaler: a full-resolution draw (not a small lookup table) reading
  // a picture rendered smaller.
  const bool upscale = mantra::CurrentUpscaler() != mantra::Upscaler::kBilinear &&
                       draw_rscale.Native() &&
                       regs.Get<reg::RB_SURFACE_INFO>().surface_pitch > 128;
  while (mask) {
    const uint32_t slot = uint32_t(std::countr_zero(mask));
    mask &= mask - 1;
    const auto fetch = regs.GetTextureFetch(slot);
    if (fetch.type != xenos::FetchConstantType::kTexture) {
      // Unbound (D3D marks the slot invalid): reads opaque black.
      for (uint32_t d = 0; d < 3; ++d) out.views[d][slot] = shader_interface_.NullTextureView(d);
      continue;
    }
    mantra::TextureCache::Binding binding = texture_cache_.Get(fetch, *this);
    if (upscale && binding.image && binding.view && binding.rscale.Below() &&
        !binding.exp_bias) {
      mantra::UpscalePass::Source source;
      source.view = binding.view;
      source.image = binding.image;
      source.writes = binding.writes;
      source.format = binding.format;
      source.width = binding.host_width;
      source.height = binding.host_height;
      source.out_width = binding.width;
      source.out_height = binding.height;
      source.scene = true;
      if (VkImageView view = upscale_pass_.Get(source, *this)) {
        binding.view = view;
        ++guest_draw_stats_.upscaled_textures;
        if (TracingThisFrame()) {
          MANTRA_FRAME_TRACE("upscaled t{} {:08X} fmt {} (vk {}) {}x{} from {}x{}", slot,
                             (fetch.base_address << 12), uint32_t(fetch.format),
                             uint32_t(source.format), binding.width,
                             binding.height, binding.host_width, binding.host_height);
        }
      }
    }
    if (!draw_textures_++) draw_texture_base_ = fetch.base_address;
    draw_resolved_texture_ |= binding.from_resolve;
    if (uint64_t(binding.width) * binding.height >
        uint64_t(draw_max_texture_ >> 16) * (draw_max_texture_ & 0xFFFF)) {
      draw_max_texture_ = (std::min(binding.width, 0xFFFFu) << 16) | std::min(binding.height, 0xFFFFu);
    }
    if (DebugNullSlot(ps, slot)) {
      out.samplers[slot] = binding.sampler;
      continue;  // leave the view null: the placeholder (transparent black)
    }
    out.views[binding.dimension][slot] = binding.view;
    out.samplers[slot] = binding.sampler;
    out.exp_bias[slot] = binding.exp_bias;
  }
}

VkDescriptorSet NativeCommandProcessor::GetTextureSet(const TextureBindings& bindings) {
  if (last_texture_set_ && last_texture_set_submission_ == submission_current_ &&
      bindings == last_texture_bindings_) {
    ++guest_draw_stats_.texture_sets_reused;
    return last_texture_set_;
  }
  VkDescriptorSet set = shader_interface_.AllocateTextureSet(bindings.views, bindings.samplers);
  if (!set) {
    return VK_NULL_HANDLE;
  }
  ++guest_draw_stats_.texture_sets;
  last_texture_bindings_ = bindings;
  last_texture_set_ = set;
  last_texture_set_submission_ = submission_current_;
  return set;
}

uint8_t* NativeCommandProcessor::AllocateStaging(uint32_t size, VkBuffer& buffer,
                                                 VkDeviceSize& offset) {
  if (!BeginCommands()) {
    return nullptr;
  }
  // More than half the ring: its own buffer, rather than a submit that may
  // still not leave room.
  if (size > mantra::ShaderInterface::kRingBytesPerSlot / 2) {
    return AllocateOversizedStaging(size, buffer, offset);
  }
  uint32_t ring_offset;
  uint8_t* data = shader_interface_.Allocate(size, ring_offset);
  if (!data) {
    // Ring full: nothing of the current draw is recorded yet, so submit.
    ++constant_stats_.ring_full;
    SubmitCommands();
    if (!BeginCommands()) {
      return nullptr;
    }
    data = shader_interface_.Allocate(size, ring_offset);
    if (!data) {
      MANTRA_WARN_ONCE("texture upload of {} bytes doesn't fit the upload ring", size);
      return nullptr;
    }
  }
  buffer = shader_interface_.ring_buffer();
  offset = ring_offset;
  return data;
}

uint8_t* NativeCommandProcessor::AllocateOversizedStaging(uint32_t size, VkBuffer& buffer,
                                                          VkDeviceSize& offset) {
  namespace util = rex::ui::vulkan::util;
  const auto& dfn = vulkan_device_->functions();
  const VkDevice device = vulkan_device_->device();
  OversizedStaging staging;
  staging.size = size;
  staging.submission = submission_current_;
  if (!util::CreateDedicatedAllocationBuffer(vulkan_device_, size,
                                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                             util::MemoryPurpose::kUpload, staging.buffer,
                                             staging.memory, &staging.memory_type,
                                             &staging.memory_size)) {
    MANTRA_WARN("texture upload of {} MB: could not allocate a staging buffer", size >> 20);
    return nullptr;
  }
  void* mapping = nullptr;
  if (dfn.vkMapMemory(device, staging.memory, 0, VK_WHOLE_SIZE, 0, &mapping) != VK_SUCCESS) {
    dfn.vkDestroyBuffer(device, staging.buffer, nullptr);
    dfn.vkFreeMemory(device, staging.memory, nullptr);
    MANTRA_WARN("texture upload of {} MB: could not map its staging buffer", size >> 20);
    return nullptr;
  }
  MANTRA_DEBUG("texture upload of {:.1f} MB through a staging buffer of its own", size / 1048576.0);
  oversized_staging_.push_back(staging);
  buffer = staging.buffer;
  offset = 0;
  return static_cast<uint8_t*>(mapping);
}

void NativeCommandProcessor::FlushOversizedStaging() {
  for (OversizedStaging& staging : oversized_staging_) {
    if (staging.flushed) continue;
    rex::ui::vulkan::util::FlushMappedMemoryRange(vulkan_device_, staging.memory,
                                                  staging.memory_type, 0, staging.memory_size,
                                                  staging.size);
    staging.flushed = true;
  }
}

void NativeCommandProcessor::FreeOversizedStaging(bool all) {
  if (oversized_staging_.empty()) return;
  const auto& dfn = vulkan_device_->functions();
  const VkDevice device = vulkan_device_->device();
  std::erase_if(oversized_staging_, [&](const OversizedStaging& staging) {
    if (!all && staging.submission > submission_completed_) return false;
    dfn.vkDestroyBuffer(device, staging.buffer, nullptr);
    dfn.vkFreeMemory(device, staging.memory, nullptr);  // unmaps it
    return true;
  });
}

VkCommandBuffer NativeCommandProcessor::BeginTransferCommands() { return BeginNonDrawCommands(); }

VkCommandBuffer NativeCommandProcessor::BeginUploadCommands() {
  if (!BeginCommands()) return VK_NULL_HANDLE;
  FrameSlot& slot = CurrentSlot();
  if (!slot.upload_buffer) return VK_NULL_HANDLE;
  if (!slot.upload_recording) {
    // Reset with the slot's pool in BeginCommands.
    VkCommandBufferBeginInfo begin_info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vulkan_device_->functions().vkBeginCommandBuffer(slot.upload_buffer, &begin_info) !=
        VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    slot.upload_recording = true;
  }
  return slot.upload_buffer;
}

// --- Rendering --------------------------------------------------------------------

VkCommandBuffer NativeCommandProcessor::BeginNonDrawCommands(std::source_location where) {
  VkCommandBuffer cmd = BeginCommands();
  EndRendering(where);
  return cmd;
}

void NativeCommandProcessor::EndRendering(std::source_location where) {
  if (!rendering_.active) {
    gpu_profiler_.end_reason.clear();
    return;
  }
  if (gpu_profiler_.mode) {
    std::string& reason = gpu_profiler_.end_reason;
    if (reason.empty()) {
      const char* file = where.file_name();
      if (const char* slash = std::strrchr(file, '/')) file = slash + 1;
      reason = fmt::format("{}:{}", file, where.line());
    }
    ++gpu_profiler_.end_reasons[reason];
    reason.clear();
  }
  rendering_backend_->End(CurrentSlot().command_buffer);
  rendering_.active = false;
  if (gpu_profiler_.mode) {
    const mantra::RenderTarget* c0 = rendering_.color[0];
    uint32_t colors = 0;
    for (const mantra::RenderTarget* rt : rendering_.color) colors += rt != nullptr;
    const mantra::RenderTarget* any = c0 ? c0 : rendering_.depth;
    const uint64_t a = uint64_t(c0 ? c0->key.base_tiles : 0xFFFF) |
                       (uint64_t(any ? any->key.pitch_px : 0) << 16) |
                       (uint64_t(any ? uint32_t(any->key.msaa) : 0) << 32) |
                       (uint64_t(colors) << 40);
    const uint64_t b = (uint64_t(rendering_.color_format[0]) << 32) |
                       (rendering_.depth ? 0x10000 | rendering_.depth->key.base_tiles : 0);
    GpuMarkHere(GpuMarkKind::kPass, a, b, gpu_profiler_.pass_draws,
                (rendering_.area.extent.width << 16) | (rendering_.area.extent.height & 0xFFFF));
  }
  gpu_profiler_.pass_draws = 0;
}

mantra::Scale NativeCommandProcessor::DrawScaleUnits(uint32_t color_mask) const {
  const RegisterFile& regs = *register_file_;
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  for (uint32_t i = 0; i < mantra::kMaxColorAttachments; ++i) {
    if (!((color_mask >> (i * 4)) & 0xF)) continue;
    const auto info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[i]);
    if (mantra::RenderTargetPool::HostColorFormat(info.color_format) == VK_FORMAT_UNDEFINED) {
      continue;
    }
    mantra::RtKey key{info.color_base & (xenos::kEdramTileCount - 1),
                      surface_info.surface_pitch, surface_info.msaa_samples,
                      mantra::RenderTargetPool::HostColorClass(info.color_format)};
    return render_targets_.ScaleFor(key);
  }
  return last_color_rscale_;
}

mantra::Scale NativeCommandProcessor::SurfaceScaleUnits() {
  const mantra::Scale rscale = mantra::RenderScaleUnits();
  return rscale.Below() && mantra::RenderTargetPool::NativeHud() ? mantra::kNativeScale : rscale;
}

bool NativeCommandProcessor::BeginDrawRendering(VkCommandBuffer cmd, uint32_t color_mask,
                                                bool use_depth, mantra::PipelineKey& key,
                                                VkRect2D& render_area, uint32_t need_rows) {
  const RegisterFile& regs = *register_file_;
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  const uint32_t pitch = surface_info.surface_pitch;
  const xenos::MsaaSamples msaa = surface_info.msaa_samples;
  const uint64_t frame = submission_current_;

  // What this draw needs.
  struct ColorTarget {
    uint32_t base = 0;
    xenos::ColorRenderTargetFormat format{};
    VkFormat host_format = VK_FORMAT_UNDEFINED;
  } colors[mantra::kMaxColorAttachments];
  uint32_t color_count = 0;
  for (uint32_t i = 0; i < mantra::kMaxColorAttachments; ++i) {
    if (!((color_mask >> (i * 4)) & 0xF)) {
      continue;
    }
    const auto info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[i]);
    colors[i].base = info.color_base;
    colors[i].format = info.color_format;
    colors[i].host_format = mantra::RenderTargetPool::HostColorFormat(info.color_format);
    color_count = i + 1;
  }
  const uint32_t depth_base = regs.Get<reg::RB_DEPTH_INFO>().depth_base;
  if (!color_count && !use_depth) {
    return false;
  }

  // Look the targets up without recording anything (creation clears, which
  // must happen outside rendering).
  mantra::RenderTarget* color_rts[mantra::kMaxColorAttachments] = {};
  mantra::RenderTarget* depth_rt = nullptr;
  bool same = rendering_.active;
  if (same && pass_split_vertices_ && rendering_.vertices >= pass_split_vertices_) {
    same = false;  // ends below; the same targets begin a new pass
    ++guest_draw_stats_.pass_splits;
  }
  auto lookup = [&](bool create) {
    for (uint32_t i = 0; i < color_count; ++i) {
      if (colors[i].host_format == VK_FORMAT_UNDEFINED) continue;
      color_rts[i] = create ? GetColorTarget(cmd, colors[i].base, pitch, msaa,
                                             colors[i].format, frame)
                            : nullptr;
    }
    if (use_depth && create) {
      // At the colors' scale (a native HUD pass gets the native twin).
      mantra::Scale rscale{0, 0};
      for (uint32_t i = 0; i < color_count && !rscale.x; ++i) {
        if (color_rts[i]) rscale = color_rts[i]->image.rscale;
      }
      if (!rscale.x) rscale = last_color_rscale_;
      depth_rt = render_targets_.GetDepth(cmd, depth_base, pitch, msaa, frame, rscale);
    }
  };
  // Cheap check against the open pass: same images and views.
  const auto key_matches = [&](const mantra::RenderTarget* rt, uint32_t base,
                               mantra::RtClass cls) {
    return rt && rt->key.base_tiles == (base & (xenos::kEdramTileCount - 1)) &&
           rt->key.pitch_px == pitch && rt->key.msaa == msaa && rt->key.cls == cls;
  };
  // A draw with all color writes off (depth/stencil only: UE3's depth
  // prepass, occlusion queries, stencil marks) between draws into the same
  // depth buffer stays in the open pass, its color attachments kept with a
  // write mask of 0. Ending the pass for it costs a store and load of every
  // attachment on tiled GPUs (Mali), ~10 times per frame in gameplay.
  // The open pass covers the rows this draw reaches (its area can be
  // smaller than the images: see RenderTarget::pass_rows).
  const auto fits_open_area = [&] {
    uint32_t open_height = UINT32_MAX;
    for (const mantra::RenderTarget* rt : rendering_.color) {
      if (rt) open_height = std::min(open_height, rt->image.height);
    }
    if (rendering_.depth) open_height = std::min(open_height, rendering_.depth->image.height);
    return std::min(need_rows ? need_rows : UINT32_MAX, open_height) <=
           rendering_.area.extent.height;
  };
  bool area_short = false;
  bool borrow_colors = false;
  if (same && !color_count && use_depth && fits_open_area() &&
      key_matches(rendering_.depth, depth_base, mantra::RtClass::kDepth) &&
      rendering_.depth->image.rscale == rendering_.rscale) {
    bool open_colors = false;
    for (const mantra::RenderTarget* rt : rendering_.color) open_colors |= rt != nullptr;
    const uint32_t open_count = open_colors ? rendering_.color_count : 0;
    // Only when the draw stays inside the pass's area (the color targets
    // can be smaller than the depth buffer).
    draw_util::Scissor scissor;
    draw_util::GetScissor(regs, scissor, true);
    if (open_count && scissor.offset[0] + scissor.extent[0] <= rendering_.area.extent.width &&
        scissor.offset[1] + scissor.extent[1] <= rendering_.area.extent.height) {
      borrow_colors = true;
      color_count = open_count;
      for (uint32_t i = 0; i < open_count; ++i) {
        colors[i].host_format = rendering_.color_format[i];
      }
      ++guest_draw_stats_.depth_only_in_pass;
    }
  }
  if (same && !borrow_colors) {
    for (uint32_t i = 0; i < mantra::kMaxColorAttachments && same; ++i) {
      const bool wanted = i < color_count && colors[i].host_format != VK_FORMAT_UNDEFINED;
      if (!wanted) {
        same = !rendering_.color[i];
      } else {
        same = key_matches(rendering_.color[i], colors[i].base,
                           mantra::RenderTargetPool::HostColorClass(colors[i].format)) &&
               rendering_.color_format[i] == colors[i].host_format;
      }
    }
    same = same && (use_depth ? key_matches(rendering_.depth, depth_base, mantra::RtClass::kDepth) &&
                                    rendering_.depth->image.rscale == rendering_.rscale
                              : !rendering_.depth);
  }
  if (same && !borrow_colors && !fits_open_area()) {
    same = false;  // ends below; a pass with a larger area begins
    area_short = true;
    ++guest_draw_stats_.area_restarts;
  }
  if (same) {
    for (uint32_t i = 0; i < color_count; ++i) {
      color_rts[i] = rendering_.color[i];
    }
    depth_rt = rendering_.depth;
  } else {
    if (gpu_profiler_.mode && rendering_.active) {
      uint32_t open_colors = 0, colors_now = 0;
      for (const mantra::RenderTarget* rt : rendering_.color) open_colors += rt != nullptr;
      for (uint32_t i = 0; i < color_count; ++i)
        colors_now += colors[i].host_format != VK_FORMAT_UNDEFINED;
      gpu_profiler_.end_reason =
          area_short ? std::string("area grown")
          : !rendering_.active || (same == false && rendering_.vertices >= pass_split_vertices_ &&
                                   pass_split_vertices_)
              ? std::string("vertex split")
              : fmt::format("targets: {} colors{} -> {} colors{}", open_colors,
                            rendering_.depth ? " + depth" : "", colors_now,
                            use_depth ? " + depth" : "");
    }
    EndRendering();
    // Their deferred clears stay pending: the pass below takes them as its
    // load ops or clears them inside.
    render_targets_.set_keep_clears(true);
    lookup(true);
    render_targets_.set_keep_clears(false);
  }

  // One render scale per pass (a native HUD target with a scaled depth
  // buffer can't share one): attachments at another scale are left out.
  mantra::Scale pass_rscale{0, 0};
  for (uint32_t i = 0; i < color_count && !pass_rscale.x; ++i) {
    if (color_rts[i]) pass_rscale = color_rts[i]->image.rscale;
  }
  if (!pass_rscale.x) {
    pass_rscale = depth_rt ? depth_rt->image.rscale : last_color_rscale_;
  } else {
    last_color_rscale_ = pass_rscale;
  }
  for (uint32_t i = 0; i < color_count; ++i) {
    if (color_rts[i] && color_rts[i]->image.rscale != pass_rscale) {
      MANTRA_WARN_ONCE("render scale: a color target at another scale is left out of a pass");
      color_rts[i] = nullptr;
    }
  }
  if (depth_rt && depth_rt->image.rscale != pass_rscale) {
    MANTRA_WARN_ONCE("render scale: depth at another scale is left out of a native pass");
    ++guest_draw_stats_.depth_scale_mismatch;
    depth_rt = nullptr;
  }

  // Pipeline key: attachment formats and samples.
  key.color_count = uint8_t(color_count);
  for (uint32_t i = 0; i < color_count; ++i) {
    key.color_formats[i] = color_rts[i] ? uint32_t(colors[i].host_format) : 0;
  }
  key.depth_format = depth_rt ? uint32_t(render_targets_.depth_format()) : 0;
  key.sample_count = uint8_t(SampleCount(msaa));
  bool any = depth_rt != nullptr;
  for (uint32_t i = 0; i < color_count; ++i) any |= color_rts[i] != nullptr;
  if (!any) {
    return false;
  }

  if (same) {
    render_area = rendering_.area;
    return true;
  }

  // New pass.
  uint32_t width = UINT32_MAX, height = UINT32_MAX;  // guest pixels
  uint32_t host_width = UINT32_MAX, host_height = UINT32_MAX;
  mantra::PassBegin pass;
  pass.formats.color_count = color_count;
  pass.formats.samples = VkSampleCountFlagBits(key.sample_count);
  for (uint32_t i = 0; i < color_count; ++i) {
    pass.formats.color[i] = VkFormat(key.color_formats[i]);
    if (mantra::RenderTarget* rt = color_rts[i]) {
      mantra::TransitionImage(vulkan_device_, cmd, rt->image,
                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              mantra::kColorAttachmentStage, mantra::kColorAttachmentAccess);
      pass.color[i] = {render_targets_.GetView(*rt, colors[i].host_format),
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
      width = std::min(width, rt->image.width);
      height = std::min(height, rt->image.height);
      host_width = std::min(host_width, rt->image.host_width);
      host_height = std::min(host_height, rt->image.host_height);
    }
  }
  if (depth_rt) {
    mantra::TransitionImage(vulkan_device_, cmd, depth_rt->image,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                            mantra::kDepthAttachmentStage, mantra::kDepthAttachmentAccess);
    pass.formats.depth_stencil = render_targets_.depth_format();
    pass.depth_stencil = {render_targets_.GetView(*depth_rt, render_targets_.depth_format()),
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    width = std::min(width, depth_rt->image.width);
    height = std::min(height, depth_rt->image.height);
    host_width = std::min(host_width, depth_rt->image.host_width);
    host_height = std::min(host_height, depth_rt->image.host_height);
  }
  // Rows: what this draw needs, what earlier passes into these targets
  // needed (so the next draws seldom regrow it), and the attachments'
  // pending clears that reach into them (taken as load ops or cleared
  // inside, below; ones wholly below are cleared on their own first, e.g.
  // an EDRAM alias's clear of the main depth buffer's rows 720-1440).
  // Whole 16-row groups. Outside the area the attachments stay as they are.
  uint32_t rows = need_rows ? need_rows : height;
  for (uint32_t i = 0; i < color_count; ++i) {
    if (color_rts[i]) rows = std::max(rows, color_rts[i]->pass_rows);
  }
  if (depth_rt) rows = std::max(rows, depth_rt->pass_rows);
  rows = std::min(height, (rows + 15) & ~15u);
  for (bool grew = true; grew && rows < height;) {
    grew = false;
    auto cover = [&](const mantra::RenderTarget* rt) {
      if (!rt) return;
      for (const auto& c : rt->pending_clears) {
        const uint64_t top = uint64_t(c.rect.offset.y) * mantra::kScaleOne / pass_rscale.y;  // guest
        const uint64_t bottom = ((uint64_t(c.rect.offset.y) + c.rect.extent.height) *
                                     mantra::kScaleOne + pass_rscale.y - 1) / pass_rscale.y;
        if (top < rows && bottom > rows) {
          rows = std::min(height, (uint32_t(bottom) + 15) & ~15u);
          grew = true;
        }
      }
    };
    for (uint32_t i = 0; i < color_count; ++i) cover(color_rts[i]);
    cover(depth_rt);
  }
  for (uint32_t i = 0; i < color_count; ++i) {
    if (color_rts[i]) color_rts[i]->pass_rows = std::max(color_rts[i]->pass_rows, rows);
  }
  if (depth_rt) depth_rt->pass_rows = std::max(depth_rt->pass_rows, rows);
  guest_draw_stats_.area_rows += rows;
  guest_draw_stats_.full_rows += height;
  // Guest pixels here and in rendering_.area; the images are larger by the
  // render scale.
  const VkRect2D guest_area = {{0, 0}, {width, rows}};
  pass.area = mantra::HostRect(guest_area, pass_rscale);
  pass.extent = {host_width, host_height};  // the smallest image (covers the area)
  // Deferred clears of the attachments: a load op (CLEAR) where one covers
  // the area, else inside the pass; ones that don't fit are applied first,
  // in their own passes, as before.
  struct InPassClear {
    uint32_t attachment;  // color index, or kMaxPassColors for depth
    mantra::RenderTarget::PendingClear clear;
  };
  std::vector<InPassClear> in_pass_clears;
  {
    std::vector<mantra::RenderTarget::PendingClear> taken;
    auto take = [&](mantra::RenderTarget& rt, mantra::PassAttachment& attachment,
                    uint32_t index) {
      taken.clear();
      render_targets_.FlushClearsOutside(cmd, rt, pass.area);
      if (!render_targets_.TakeClearsForPass(rt, attachment.view, pass.area, attachment, taken)) {
        render_targets_.FlushClears(cmd, rt);
        return;
      }
      for (const auto& c : taken) in_pass_clears.push_back({index, c});
    };
    for (uint32_t i = 0; i < color_count; ++i) {
      if (color_rts[i]) take(*color_rts[i], pass.color[i], i);
    }
    if (depth_rt) take(*depth_rt, pass.depth_stencil, mantra::kMaxPassColors);
  }
  GpuMarkHere(GpuMarkKind::kSetup);
  gpu_profiler_.pass_draws = 0;
  {
    Crumb crumb;
    crumb.kind = CrumbKind::kPass;
    const mantra::RenderTarget* rt = color_count && color_rts[0] ? color_rts[0] : depth_rt;
    crumb.base = rt ? rt->key.base_tiles : 0xFFFF;
    crumb.format = color_count && color_rts[0] ? uint32_t(colors[0].host_format) : 0;
    crumb.flags = depth_rt ? kCrumbDepth : 0;
    crumb.textures = uint8_t(color_count);  // color attachments
    crumb.count = pass_rscale.x | (pass_rscale.y << 16);  // render scale units (kScaleOne = 1x), x | y << 16
    crumb.width = uint16_t(std::min(pass.area.extent.width, 0xFFFFu));
    crumb.height = uint16_t(std::min(pass.area.extent.height, 0xFFFFu));
    crumb.extra = (std::min(pass.extent.width, 0xFFFFu) << 16) | std::min(pass.extent.height, 0xFFFFu);
    AddCrumb(crumb);
  }
  rendering_backend_->Begin(cmd, pass);
  ++guest_draw_stats_.render_passes;
  for (const InPassClear& c : in_pass_clears) {
    VkClearAttachment clear = {};
    clear.aspectMask = c.clear.aspects;
    clear.colorAttachment = c.attachment < mantra::kMaxPassColors ? c.attachment : 0;
    clear.clearValue = c.clear.value;
    VkClearRect rect = {};
    rect.rect = c.clear.rect;
    rect.layerCount = 1;
    vulkan_device_->functions().vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
  }

  rendering_ = {};
  rendering_.active = true;
  for (uint32_t i = 0; i < color_count; ++i) {
    rendering_.color[i] = color_rts[i];
    rendering_.color_format[i] = color_rts[i] ? colors[i].host_format : VK_FORMAT_UNDEFINED;
  }
  rendering_.color_count = color_count;
  rendering_.depth = depth_rt;
  rendering_.area = guest_area;
  rendering_.rscale = pass_rscale;
  render_area = guest_area;
  return true;
}

// --- Geometry ---------------------------------------------------------------------

NativeCommandProcessor::DrawResult NativeCommandProcessor::UploadIndices(
    xenos::PrimitiveType prim_type, uint32_t index_count, IndexBufferInfo* index_buffer_info,
    bool restart_allowed, GeometryUpload& upload, IndexRange& range) {
  const RegisterFile& regs = *register_file_;
  const bool quad_list = prim_type == xenos::PrimitiveType::kQuadList;
  const bool line_loop = prim_type == xenos::PrimitiveType::kLineLoop;
  const bool guest_indexed = index_buffer_info && index_buffer_info->guest_base;
  range = {};
  range.max = index_count ? index_count - 1 : 0;
  if (!guest_indexed && !quad_list && !line_loop) {
    upload.indexed = false;
    upload.draw_count = index_count;
    return DrawResult::kDrawn;
  }

  // Guest indices go through the buffer cache, keyed by everything the
  // conversion depends on.
  mantra::BufferCache::Key key;
  std::memset(&key, 0, sizeof(key));
  const uint8_t* src = nullptr;
  bool is_32 = false, use_reset = false;
  uint32_t reset_index = 0;
  if (guest_indexed) {
    is_32 = index_buffer_info->format == xenos::IndexFormat::kInt32;
    const uint32_t address = index_buffer_info->guest_base & kGuestPhysicalMemoryMask;
    src = memory_->TranslatePhysical<const uint8_t*>(address);
    if (!src) {
      return DrawResult::kSkipped;
    }
    use_reset = regs.Get<reg::PA_SU_SC_MODE_CNTL>().multi_prim_ib_ena != 0;
    reset_index =
        regs.Get<reg::VGT_MULTI_PRIM_IB_RESET_INDX>().reset_indx & (is_32 ? 0xFFFFFF : 0xFFFF);
    range.restart = use_reset && restart_allowed;
    key.start = address;
    key.length = index_count * (is_32 ? 4 : 2);
    key.kind = mantra::BufferCache::Kind::kIndex;
    key.params[0] = index_count;
    key.params[1] = uint32_t(is_32) | (uint32_t(index_buffer_info->endianness) << 1) |
                    (uint32_t(use_reset) << 4) | (uint32_t(range.restart) << 5) |
                    (uint32_t(quad_list) << 6) | (uint32_t(line_loop) << 7);
    key.params[2] = use_reset ? reset_index : 0;
    mantra::BufferCache::Data data;
    if (buffer_cache_.Lookup(key, data)) {
      range.min = data.meta[0];
      range.max = data.meta[1];
      upload.indexed = true;
      upload.index_buffer = data.buffer;
      upload.index_offset = data.offset;
      upload.draw_count = data.meta[2];
      upload.index_type = data.meta[3] ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
      return DrawResult::kDrawn;
    }
  }

  // Indices: guest indices (endian-swapped) or a generated sequence when the
  // primitive type has to be converted.
  std::vector<uint32_t> indices(index_count);
  if (guest_indexed) {
    range.min = UINT32_MAX;
    range.max = 0;
    for (uint32_t i = 0; i < index_count; ++i) {
      uint32_t v;
      if (is_32) {
        uint32_t raw;
        std::memcpy(&raw, src + i * 4, 4);
        v = xenos::GpuSwap(raw, index_buffer_info->endianness) & 0xFFFFFF;
      } else {
        uint16_t raw;
        std::memcpy(&raw, src + i * 2, 2);
        v = xenos::GpuSwap(raw, index_buffer_info->endianness);
      }
      if (use_reset && v == reset_index) {
        indices[i] = UINT32_MAX;
        continue;
      }
      indices[i] = v;
      range.min = std::min(range.min, v);
      range.max = std::max(range.max, v);
    }
    if (range.min > range.max) {
      return DrawResult::kSkipped;  // only reset indices
    }
    if (use_reset && !range.restart) {
      // No host restart for this topology: point reset indices at a valid
      // vertex instead of past the uploaded range.
      for (uint32_t& v : indices) {
        if (v == UINT32_MAX) v = range.min;
      }
    }
  } else {
    for (uint32_t i = 0; i < index_count; ++i) indices[i] = i;
  }
  if (quad_list) {
    std::vector<uint32_t> triangles;
    triangles.reserve(index_count / 4 * 6);
    for (uint32_t q = 0; q + 3 < uint32_t(indices.size()); q += 4) {
      const uint32_t* v = &indices[q];
      triangles.insert(triangles.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    indices = std::move(triangles);
  } else if (line_loop && !indices.empty()) {
    indices.push_back(indices.front());
  }

  // Host indices are the guest ones; vertex_offset (-min) rebases them onto
  // the vertex bindings, which start at vertex `min`.
  const bool host_32 = range.max > 0xFFFE || range.restart;
  const uint32_t index_size = host_32 ? 4 : 2;
  const uint32_t bytes = std::max<uint32_t>(uint32_t(indices.size()) * index_size, 4);
  mantra::BufferCache::Data data;
  uint8_t* dest = nullptr;
  if (guest_indexed) {
    dest = buffer_cache_.Reserve(key, bytes, submission_current_, data);
  }
  const bool cached = dest != nullptr;
  if (cached) {
    upload.index_buffer = data.buffer;
    upload.index_offset = data.offset;
  } else {
    uint32_t offset;
    dest = shader_interface_.Allocate(bytes, offset);
    if (!dest) {
      return DrawResult::kFailed;  // ring full; the caller submits and retries
    }
    upload.index_buffer = shader_interface_.ring_buffer();
    upload.index_offset = offset;
    guest_draw_stats_.index_bytes += bytes;
  }
  if (host_32) {
    std::memcpy(dest, indices.data(), indices.size() * 4);
  } else {
    auto* out = reinterpret_cast<uint16_t*>(dest);
    for (size_t i = 0; i < indices.size(); ++i) out[i] = uint16_t(indices[i]);
  }
  upload.indexed = true;
  upload.index_type = host_32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
  upload.draw_count = uint32_t(indices.size());
  if (cached) {
    data.meta[0] = range.min;
    data.meta[1] = range.max;
    data.meta[2] = upload.draw_count;
    data.meta[3] = host_32 ? 1 : 0;
    buffer_cache_.Commit(key, data);
  }
  return DrawResult::kDrawn;
}

bool NativeCommandProcessor::VertexFormatSupported(VkFormat format) {
  if (uint32_t(format) >= std::size(vertex_format_support_)) return true;
  int8_t& known = vertex_format_support_[format];
  if (!known) {
    // Turnip (Mesa, often a custom build on Android) decodes them itself by
    // default: exploding vertices were seen on two such builds and scaled
    // fetches are the likeliest cause. The CPU path is Mali's, and its
    // results are cached. MANTRA_FORCE_VERTEX_DECODE=0/1 overrides.
    const bool turnip =
        vulkan_device_->properties().driverID == VK_DRIVER_ID_MESA_TURNIP;
    static const bool force = [turnip] {
      const char* env = std::getenv("MANTRA_FORCE_VERTEX_DECODE");
      if (env && *env) return std::strcmp(env, "0") != 0;
      if (turnip) MANTRA_INFO("Turnip: scaled vertex formats decoded on the CPU");
      return turnip;
    }();
    const bool scaled =
        format == VK_FORMAT_R8G8B8A8_SSCALED || format == VK_FORMAT_R8G8B8A8_USCALED ||
        format == VK_FORMAT_A2B10G10R10_SSCALED_PACK32 ||
        format == VK_FORMAT_A2B10G10R10_USCALED_PACK32 || format == VK_FORMAT_R16G16_SSCALED ||
        format == VK_FORMAT_R16G16_USCALED || format == VK_FORMAT_R16G16B16A16_SSCALED ||
        format == VK_FORMAT_R16G16B16A16_USCALED;
    VkFormatProperties props = {};
    vulkan_device_->vulkan_instance()->functions().vkGetPhysicalDeviceFormatProperties(
        vulkan_device_->physical_device(), format, &props);
    const bool supported = (props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
                           !(force && scaled);
    known = supported ? 1 : -1;
    if (!supported) {
      MANTRA_INFO("vertex format {} {}: decoded on the CPU", uint32_t(format),
                  force && scaled ? "forced" : "not supported by the GPU");
    }
  }
  return known > 0;
}

bool NativeCommandProcessor::CachedVertexData(uint32_t buffer_address, uint32_t buffer_size,
                                              xenos::Endian endian, uint32_t start,
                                              uint32_t size, VkBuffer& buffer,
                                              VkDeviceSize& offset) {
  // Small buffers are cached whole; larger ones (streaming rings, big shared
  // buffers) in 64 KB-aligned spans around what the draw reads.
  constexpr uint32_t kWholeBufferLimit = 1u << 20;
  constexpr uint32_t kSpanAlignment = 64u << 10;
  // Attribute reads may run a little past the last vertex's stride (the
  // vertex extent is offset + 16); that much zero padding follows the data.
  constexpr uint32_t kPadding = 16;
  const uint64_t buffer_end = uint64_t(buffer_address) + buffer_size;
  if (!buffer_size || start < buffer_address || start >= buffer_end) {
    return false;
  }
  uint64_t entry_start = buffer_address, entry_end = buffer_end;
  if (buffer_size > kWholeBufferLimit) {
    entry_start = std::max<uint64_t>(buffer_address, start & ~uint64_t(kSpanAlignment - 1));
    entry_end = std::min<uint64_t>(
        buffer_end, (uint64_t(start) + size + kSpanAlignment - 1) & ~uint64_t(kSpanAlignment - 1));
  }
  if (uint64_t(start) + size > entry_end + kPadding) {
    return false;  // reads past the end of the buffer
  }
  mantra::BufferCache::Key key;
  std::memset(&key, 0, sizeof(key));
  key.start = uint32_t(entry_start);
  key.length = uint32_t(entry_end - entry_start);
  key.kind = mantra::BufferCache::Kind::kVertex;
  key.params[0] = uint32_t(endian);
  mantra::BufferCache::Data data;
  if (!buffer_cache_.Lookup(key, data)) {
    uint8_t* dest = buffer_cache_.Reserve(key, key.length + kPadding, submission_current_, data);
    if (!dest) {
      return false;
    }
    const uint32_t* src = memory_->TranslatePhysical<const uint32_t*>(key.start);
    if (!src) {
      return false;  // the reservation stays invalid
    }
    auto* out = reinterpret_cast<uint32_t*>(dest);
    const uint32_t words = key.length / 4;
    for (uint32_t w = 0; w < words; ++w) {
      out[w] = xenos::GpuSwap(src[w], endian);
    }
    std::memset(dest + words * 4, 0, key.length + kPadding - words * 4);
    buffer_cache_.Commit(key, data);
  }
  buffer = data.buffer;
  offset = data.offset + (start - key.start);
  return true;
}

NativeCommandProcessor::DrawResult NativeCommandProcessor::UploadGeometry(
    const MantraShader& vs, xenos::PrimitiveType prim_type, uint32_t index_count,
    IndexBufferInfo* index_buffer_info, bool restart_allowed, mantra::PipelineKey& key,
    GeometryUpload& upload, uint32_t& spec_constants) {
  const RegisterFile& regs = *register_file_;
  const uint32_t index_base = regs[XE_GPU_REG_VGT_INDX_OFFSET] & 0xFFFFFF;

  IndexRange range;
  const DrawResult indices =
      UploadIndices(prim_type, index_count, index_buffer_info, restart_allowed, upload, range);
  if (indices != DrawResult::kDrawn) {
    return indices;
  }
  upload.vertex_offset = upload.indexed ? -int32_t(range.min) : 0;
  upload.vertex_index_base = (upload.indexed ? range.min : 0) + index_base;
  key.primitive_restart = range.restart ? 1 : 0;

  // Vertex buffers: one binding per fetch constant, starting at vertex
  // min + VGT_INDX_OFFSET, endian-swapped per dword with the fetch constant's
  // endianness. Served from the buffer cache, or copied into the ring when
  // they can't be cached.
  const uint64_t first_vertex = uint64_t(range.min) + index_base;
  const uint32_t vertex_count = range.max - range.min + 1;
  uint32_t binding_fetch_constants[mantra::kMaxVertexBindings];
  uint32_t binding_count = 0;
  bool packed_normal = false;
  bool need_zero_binding = false;
  uint32_t attribute_count = 0;
  uint32_t zero_binding_attributes[mantra::kMaxVertexAttributes];
  uint32_t zero_attribute_count = 0;
  struct Expanded {
    uint32_t attribute;
    const MantraShader::VertexInput* in;
  };
  Expanded expanded[mantra::kMaxVertexAttributes];
  uint32_t expanded_count = 0;
  // Packed 10:11:11 normals: the translation decodes the inputs whose
  // container fetch was packed (one spec constant for all of them). The driver
  // sets fetch formats per vertex declaration, so a normalized cache match can
  // get packed data on an input the translation reads as plain floats, and
  // plain data on one it decodes. Then the decode is turned off and the packed
  // inputs are decoded on the CPU (their float bits for uint4 inputs).
  using VF = xenos::VertexFormat;
  auto runtime_packed = [](const MantraShader::VertexInput& in) {
    return in.valid && (in.format == VF::k_10_11_11 || in.format == VF::k_11_11_10);
  };
  auto shader_decodes = [&](const MantraShader::VertexInput& in) {
    return in.container_packed >= 0 ? in.container_packed == 1 : runtime_packed(in);
  };
  bool decode_mismatch = false;
  for (const MantraShader::VertexInput& in : vs.vertex_inputs) {
    if (in.valid && in.is_uint && shader_decodes(in) && !runtime_packed(in)) {
      decode_mismatch = true;
    }
  }
  bool shader_decode_used = false;
  for (const MantraShader::VertexInput& in : vs.vertex_inputs) {
    if (attribute_count >= mantra::kMaxVertexAttributes) break;
    auto& attr = key.attributes[attribute_count++];
    attr.location = uint8_t(in.location);
    const VkFormat format = in.valid ? VertexAttributeFormat(in, packed_normal)
                                     : VK_FORMAT_UNDEFINED;
    const auto fetch = in.valid ? regs.GetVertexFetch(in.fetch_constant)
                                : xenos::xe_gpu_vertex_fetch_t{};
    const bool packed_format = in.format == VF::k_10_11_11 || in.format == VF::k_11_11_10;
    // Packed data the shader won't decode: decoded here instead.
    const bool cpu_unpack =
        in.is_uint && packed_format && (decode_mismatch || !shader_decodes(in));
    if (in.is_uint && packed_format && !cpu_unpack) shader_decode_used = true;
    // XenosRecomp's uint4 inputs (NORMAL, TANGENT, BINORMAL) are asfloat()ed
    // unless they are packed 10:11:11: give them the fetched floats' bits.
    const bool uint_as_float_bits =
        in.is_uint && !packed_format &&
        (in.format == VF::k_8_8_8_8 || in.format == VF::k_2_10_10_10 ||
         in.format == VF::k_16_16 || in.format == VF::k_16_16_16_16 ||
         in.format == VF::k_16_16_FLOAT || in.format == VF::k_16_16_16_16_FLOAT);
    // A float input in a format the GPU can't fetch (scaled formats on
    // Android GPUs): decoded on the CPU.
    const bool host_unsupported = !in.is_uint && format != VK_FORMAT_UNDEFINED &&
                                  VertexElementWords(in.format) &&
                                  !VertexFormatSupported(format);
    if (in.valid && fetch.type == xenos::FetchConstantType::kVertex && in.offset_words >= 0 &&
        (vs.vertex_index_divisor > 1 || host_unsupported ||
         (!in.is_uint && (packed_format || (in.exp_adjust && VertexElementWords(in.format)))) ||
         uint_as_float_bits || cpu_unpack ||
         (in.is_uint && in.exp_adjust && !packed_format &&
                                VertexElementWords(in.format)))) {
      // No Vulkan vertex format (10:11:11, a scaled fetch, float bits for a
      // uint input), or fetched at vertex index / divisor: decoded on the
      // CPU into a float4 binding.
      if (expanded_count >= mantra::kMaxVertexAttributes) return DrawResult::kSkipped;
      expanded[expanded_count++] = {attribute_count - 1, &in};
      attr.format = uint32_t(in.is_uint ? VK_FORMAT_R32G32B32A32_UINT
                                        : VK_FORMAT_R32G32B32A32_SFLOAT);
      attr.offset = 0;
      continue;
    }
    if (format == VK_FORMAT_UNDEFINED || fetch.type != xenos::FetchConstantType::kVertex ||
        in.offset_words < 0) {
      // Fed zeros from a dedicated binding.
      ++guest_draw_stats_.missing_inputs;
      {
        static std::mutex zero_log_mutex;
        static std::unordered_set<uint64_t> zero_logged;
        std::lock_guard lock(zero_log_mutex);
        if (zero_logged.insert(vs.ucode_data_hash() ^ (uint64_t(in.location) << 58)).second) {
          MANTRA_WARN("zero-fed input: vs {:016X} loc {} usage {} uint {} valid {} fc {} "
                      "fmt {} signed {} norm {} offset {} stride {} fetch type {}",
                      vs.ucode_data_hash(), in.location, uint32_t(in.usage), in.is_uint,
                      in.valid, in.fetch_constant, uint32_t(in.format), in.is_signed,
                      in.normalized, in.offset_words, in.stride_words, uint32_t(fetch.type));
        }
      }
      attr.format = uint32_t(in.is_uint ? VK_FORMAT_R32G32B32A32_UINT
                                        : VK_FORMAT_R32G32B32A32_SFLOAT);
      attr.offset = 0;
      zero_binding_attributes[zero_attribute_count++] = attribute_count - 1;
      need_zero_binding = true;
      continue;
    }
    uint32_t binding = 0;
    while (binding < binding_count && binding_fetch_constants[binding] != in.fetch_constant) {
      ++binding;
    }
    if (binding == binding_count) {
      if (binding_count >= mantra::kMaxVertexBindings - 1) {
        return DrawResult::kSkipped;
      }
      binding_fetch_constants[binding_count] = in.fetch_constant;
      key.binding_strides[binding_count] = in.stride_words * 4;
      ++binding_count;
    }
    attr.binding = uint8_t(binding);
    attr.format = uint32_t(format);
    attr.offset = uint16_t(in.offset_words * 4);
  }
  // Only when the shader's decode is wanted (VertexAttributeFormat's
  // packed_normal also counts inputs unpacked on the CPU).
  (void)packed_normal;
  if (shader_decode_used) {
    spec_constants |= 1u << 0;  // SPEC_CONSTANT_R11G11B10_NORMAL
  }

  for (uint32_t b = 0; b < binding_count; ++b) {
    const auto fetch = regs.GetVertexFetch(binding_fetch_constants[b]);
    const uint32_t stride = key.binding_strides[b];
    const uint32_t buffer_address = (uint32_t(fetch.address) << 2) & kGuestPhysicalMemoryMask;
    const uint64_t buffer_size = uint64_t(fetch.size) << 2;
    // Bytes the attributes of one vertex reach.
    uint32_t vertex_extent = std::max<uint32_t>(stride, 4);
    for (uint32_t a = 0; a < attribute_count; ++a) {
      if (key.attributes[a].binding == b) {
        vertex_extent = std::max<uint32_t>(vertex_extent, key.attributes[a].offset + 16);
      }
    }
    const uint64_t start = stride ? first_vertex * stride : 0;
    const uint64_t size64 =
        stride ? uint64_t(vertex_count - 1) * stride + vertex_extent : vertex_extent;
    if (start + size64 <= 0xFFFFFFFFu - buffer_address &&
        CachedVertexData(buffer_address, uint32_t(std::min<uint64_t>(buffer_size, 0xFFFFFFFFu)),
                         fetch.endian, uint32_t(buffer_address + start), uint32_t(size64),
                         upload.binding_buffers[b], upload.binding_offsets[b])) {
      continue;
    }
    if (size64 > kMaxVertexUpload) {
      MANTRA_WARN_ONCE("draw with {} bytes of uncacheable vertex data, skipping", size64);
      return DrawResult::kSkipped;
    }
    const uint32_t size = uint32_t((size64 + 3) & ~uint64_t(3));
    uint32_t offset;
    uint8_t* dest = shader_interface_.Allocate(size, offset);
    if (!dest) {
      return DrawResult::kFailed;  // ring full; the caller submits and retries
    }
    const uint32_t* src = memory_->TranslatePhysical<const uint32_t*>(buffer_address);
    const uint64_t available = start < buffer_size ? buffer_size - start : 0;
    const uint32_t copy_words = uint32_t(std::min<uint64_t>(available, size) / 4);
    auto* out = reinterpret_cast<uint32_t*>(dest);
    if (src) {
      src += start / 4;
      for (uint32_t w = 0; w < copy_words; ++w) {
        out[w] = xenos::GpuSwap(src[w], fetch.endian);
      }
    }
    std::memset(out + (src ? copy_words : 0), 0, size - (src ? copy_words : 0) * 4);
    upload.binding_buffers[b] = shader_interface_.ring_buffer();
    upload.binding_offsets[b] = offset;
    guest_draw_stats_.vertex_bytes += size;
  }
  for (uint32_t e = 0; e < expanded_count; ++e) {
    if (binding_count >= mantra::kMaxVertexBindings - 1) {
      return DrawResult::kSkipped;
    }
    const MantraShader::VertexInput& in = *expanded[e].in;
    const auto fetch = regs.GetVertexFetch(in.fetch_constant);
    const uint32_t size = vertex_count * 16;
    if (size > kMaxVertexUpload) {
      MANTRA_WARN_ONCE("draw with {} bytes of expanded vertex data, skipping", size);
      return DrawResult::kSkipped;
    }
    const uint32_t buffer_words = fetch.size;
    const uint32_t buffer_base = fetch.address;  // in dwords
    const uint32_t* membase = memory_->TranslatePhysical<const uint32_t*>(0);
    const uint32_t element_words = VertexElementWords(in.format);
    // Decodes `count` vertices starting at vertex index `first` into `dest`
    // (upload memory: write-combined, so scattered or repeated writes to it
    // are very slow). Decoded in cached memory first, then copied once.
    const bool raw_packed = in.is_uint &&
                            (in.format == xenos::VertexFormat::k_10_11_11 ||
                             in.format == xenos::VertexFormat::k_11_11_10) &&
                            !decode_mismatch && shader_decodes(in);
    auto decode = [&](float* dest, uint64_t first, uint32_t count) {
      const auto decode_start = std::chrono::steady_clock::now();
      expanded_scratch_.resize(size_t(count) * 4);
      float* const out = expanded_scratch_.data();
      const bool contiguous = vs.vertex_index_divisor <= 1;
      for (uint32_t v = 0; v < count; ++v) {
        const uint64_t element = contiguous ? first + v : (first + v) / vs.vertex_index_divisor;
        const uint64_t word = element * in.stride_words + uint64_t(in.offset_words);
        uint32_t words[4] = {};
        if (word + element_words <= buffer_words) {
          const uint32_t address = ((buffer_base + uint32_t(word)) << 2) & kGuestPhysicalMemoryMask;
          if (address + element_words * 4 <= kGuestPhysicalMemoryMask + 1u) {
            for (uint32_t i = 0; i < element_words; ++i) {
              words[i] = xenos::GpuSwap(membase[(address >> 2) + i], fetch.endian);
            }
          } else {
            for (uint32_t i = 0; i < element_words; ++i) {
              const uint32_t a = ((buffer_base + uint32_t(word + i)) << 2) & kGuestPhysicalMemoryMask;
              words[i] = xenos::GpuSwap(membase[a >> 2], fetch.endian);
            }
          }
        } else {
          for (uint32_t i = 0; i < element_words; ++i) {
            if (word + i < buffer_words) {
              const uint32_t a = ((buffer_base + uint32_t(word + i)) << 2) & kGuestPhysicalMemoryMask;
              words[i] = xenos::GpuSwap(membase[a >> 2], fetch.endian);
            }
          }
        }
        if (raw_packed) {
          // Packed normal: the shader unpacks the raw word itself.
          std::memcpy(out + v * 4, words, 4);
          std::memset(out + v * 4 + 1, 0, 12);
        } else {
          DecodeVertexElement(in, words, out + v * 4);
        }
      }
      std::memcpy(dest, out, size_t(count) * 16);
      guest_draw_stats_.expand_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                  std::chrono::steady_clock::now() - decode_start)
                                                  .count());
    };
    // Static meshes are drawn many times per frame (and skinned ones once per
    // submesh over the whole vertex range): keep the decoded elements in the
    // buffer cache, per 4096-element span of large buffers.
    VkBuffer cached_buffer = VK_NULL_HANDLE;
    VkDeviceSize cached_offset = 0;
    if (vs.vertex_index_divisor <= 1 && in.stride_words) {
      constexpr uint64_t kSpanElements = 4096;
      const uint64_t buffer_elements = buffer_words / in.stride_words;
      uint64_t span_begin = 0, span_end = buffer_elements;
      if (buffer_elements > 4 * kSpanElements) {
        span_begin = first_vertex & ~(kSpanElements - 1);
        span_end = std::min<uint64_t>(
            buffer_elements, (first_vertex + vertex_count + kSpanElements - 1) & ~(kSpanElements - 1));
      }
      const uint64_t source_start =
          uint64_t((buffer_base << 2) & kGuestPhysicalMemoryMask) + span_begin * in.stride_words * 4;
      const uint64_t source_length = (span_end - span_begin) * in.stride_words * 4;
      if (span_end > span_begin && first_vertex + vertex_count <= span_end &&
          source_start + source_length <= kGuestPhysicalMemoryMask + 1ull &&
          (span_end - span_begin) * 16 <= kMaxVertexUpload) {
        mantra::BufferCache::Key cache_key;
        std::memset(&cache_key, 0, sizeof(cache_key));
        cache_key.start = uint32_t(source_start);
        cache_key.length = uint32_t(source_length);
        cache_key.kind = mantra::BufferCache::Kind::kExpandedVertex;
        cache_key.params[0] = uint32_t(fetch.endian);
        cache_key.params[1] = uint32_t(in.format) | (in.is_signed ? 1u << 8 : 0) |
                              (in.normalized ? 1u << 9 : 0) | (in.is_uint ? 1u << 10 : 0);
        cache_key.params[2] = in.stride_words;
        cache_key.params[3] = uint32_t(in.offset_words);
        cache_key.params[4] = uint32_t(in.exp_adjust);
        mantra::BufferCache::Data data;
        if (buffer_cache_.Lookup(cache_key, data)) {
          cached_buffer = data.buffer;
        } else {
          const uint32_t span_bytes = uint32_t((span_end - span_begin) * 16);
          if (uint8_t* dest = buffer_cache_.Reserve(cache_key, span_bytes, submission_current_, data)) {
            decode(reinterpret_cast<float*>(dest), span_begin, uint32_t(span_end - span_begin));
            buffer_cache_.Commit(cache_key, data);
            cached_buffer = data.buffer;
            guest_draw_stats_.vertex_bytes += span_bytes;
          }
        }
        if (cached_buffer != VK_NULL_HANDLE) {
          cached_offset = data.offset + (first_vertex - span_begin) * 16;
        }
      }
    }
    VkBuffer binding_buffer = cached_buffer;
    VkDeviceSize binding_offset = cached_offset;
    if (binding_buffer == VK_NULL_HANDLE) {
      uint32_t offset;
      auto* out = reinterpret_cast<float*>(shader_interface_.Allocate(size, offset));
      if (!out) {
        return DrawResult::kFailed;
      }
      decode(out, first_vertex, vertex_count);
      binding_buffer = shader_interface_.ring_buffer();
      binding_offset = offset;
      guest_draw_stats_.vertex_bytes += size;
    }
    const uint32_t b = binding_count++;
    key.binding_strides[b] = 16;
    upload.binding_buffers[b] = binding_buffer;
    upload.binding_offsets[b] = binding_offset;
    key.attributes[expanded[e].attribute].binding = uint8_t(b);
    ++guest_draw_stats_.expanded_inputs;
  }
  if (need_zero_binding) {
    const uint32_t b = binding_count++;
    uint32_t offset;
    uint8_t* dest = shader_interface_.Allocate(16, offset);
    if (!dest) {
      return DrawResult::kFailed;
    }
    std::memset(dest, 0, 16);
    key.binding_strides[b] = 0;
    upload.binding_buffers[b] = shader_interface_.ring_buffer();
    upload.binding_offsets[b] = offset;
    for (uint32_t i = 0; i < zero_attribute_count; ++i) {
      key.attributes[zero_binding_attributes[i]].binding = uint8_t(b);
    }
  }
  key.binding_count = uint8_t(binding_count);
  key.attribute_count = uint8_t(attribute_count);
  upload.binding_count = binding_count;
  return DrawResult::kDrawn;
}

NativeCommandProcessor::DrawResult NativeCommandProcessor::UploadRectListFallback(
    const MantraShader& vs, uint32_t index_count, IndexBufferInfo* index_buffer_info,
    mantra::PipelineKey& key, GeometryUpload& upload, uint32_t& spec_constants) {
  const RegisterFile& regs = *register_file_;
  using VF = xenos::VertexFormat;
  const uint32_t rects = index_count / 3;
  const uint32_t inputs = uint32_t(std::min<size_t>(vs.vertex_inputs.size(),
                                                    mantra::kMaxVertexAttributes));
  if (!rects || !inputs || vs.vertex_index_divisor > 1) {
    return DrawResult::kSkipped;
  }
  const uint32_t stride = inputs * 16;
  const uint64_t size = uint64_t(rects) * 6 * stride;
  if (size > kMaxVertexUpload) {
    MANTRA_WARN_ONCE("rectangle list with {} bytes of vertex data, skipping", size);
    return DrawResult::kSkipped;
  }

  // The guest vertex indices.
  const uint32_t index_base = regs[XE_GPU_REG_VGT_INDX_OFFSET] & 0xFFFFFF;
  std::vector<uint32_t>& indices = rect_indices_scratch_;
  indices.resize(size_t(rects) * 3);
  if (index_buffer_info && index_buffer_info->guest_base) {
    const bool is_32 = index_buffer_info->format == xenos::IndexFormat::kInt32;
    const uint8_t* src = memory_->TranslatePhysical<const uint8_t*>(
        index_buffer_info->guest_base & kGuestPhysicalMemoryMask);
    if (!src) return DrawResult::kSkipped;
    for (uint32_t i = 0; i < rects * 3; ++i) {
      uint32_t v;
      if (is_32) {
        std::memcpy(&v, src + i * 4, 4);
        v = xenos::GpuSwap(v, index_buffer_info->endianness);
      } else {
        uint16_t h;
        std::memcpy(&h, src + i * 2, 2);
        v = xenos::GpuSwap(h, index_buffer_info->endianness);
      }
      indices[i] = (v + index_base) & 0xFFFFFF;
    }
  } else {
    for (uint32_t i = 0; i < rects * 3; ++i) indices[i] = index_base + i;
  }

  // Each input decoded per guest vertex as a float4 (uint4 inputs: the float
  // bits, or the raw word of a packed normal the shader decodes itself).
  auto runtime_packed = [](const MantraShader::VertexInput& in) {
    return in.valid && (in.format == VF::k_10_11_11 || in.format == VF::k_11_11_10);
  };
  auto shader_decodes = [&](const MantraShader::VertexInput& in) {
    return in.container_packed >= 0 ? in.container_packed == 1 : runtime_packed(in);
  };
  bool decode_mismatch = false;
  for (const MantraShader::VertexInput& in : vs.vertex_inputs) {
    if (in.valid && in.is_uint && shader_decodes(in) && !runtime_packed(in)) decode_mismatch = true;
  }
  int position = -1;
  bool raw[mantra::kMaxVertexAttributes] = {};
  for (uint32_t a = 0; a < inputs; ++a) {
    const MantraShader::VertexInput& in = vs.vertex_inputs[a];
    raw[a] = in.is_uint && runtime_packed(in) && !decode_mismatch && shader_decodes(in);
    if (raw[a]) spec_constants |= 1u << 0;  // SPEC_CONSTANT_R11G11B10_NORMAL
    if (position < 0 && !in.is_uint && in.valid &&
        (in.usage == mantra::shader_cache::DeclUsage::kPosition ||
         in.usage == mantra::shader_cache::DeclUsage::kPositionT)) {
      position = int(a);
    }
  }
  if (position < 0) position = 0;
  const uint32_t* membase = memory_->TranslatePhysical<const uint32_t*>(0);
  std::vector<float>& decoded = expanded_scratch_;
  decoded.assign(size_t(rects) * 3 * inputs * 4, 0.0f);
  for (uint32_t a = 0; a < inputs; ++a) {
    const MantraShader::VertexInput& in = vs.vertex_inputs[a];
    const auto fetch = in.valid ? regs.GetVertexFetch(in.fetch_constant)
                                : xenos::xe_gpu_vertex_fetch_t{};
    const uint32_t element_words = VertexElementWords(in.format);
    if (!in.valid || fetch.type != xenos::FetchConstantType::kVertex || in.offset_words < 0 ||
        !element_words) {
      continue;  // zeros, as UploadGeometry feeds them
    }
    for (uint32_t v = 0; v < rects * 3; ++v) {
      const uint64_t word = uint64_t(indices[v]) * in.stride_words + uint64_t(in.offset_words);
      uint32_t words[4] = {};
      for (uint32_t i = 0; i < element_words; ++i) {
        if (word + i < fetch.size) {
          const uint32_t address =
              ((uint32_t(fetch.address) + uint32_t(word + i)) << 2) & kGuestPhysicalMemoryMask;
          words[i] = xenos::GpuSwap(membase[address >> 2], fetch.endian);
        }
      }
      float* out = &decoded[(size_t(v) * inputs + a) * 4];
      if (raw[a]) {
        std::memcpy(out, words, 4);
      } else {
        DecodeVertexElement(in, words, out);
      }
    }
  }

  uint32_t offset;
  auto* dest = reinterpret_cast<float*>(shader_interface_.Allocate(uint32_t(size), offset));
  if (!dest) {
    return DrawResult::kFailed;  // ring full; the caller submits and retries
  }
  // As the geometry shader (shaders/rect_list.geom): the vertex opposite the
  // longest edge is the corner c between the given edges; the fourth is
  // a + b - c. Triangles (c, a, b) and (b, a, d) keep the input's winding.
  std::vector<float>& out = rect_out_scratch_;
  out.resize(size_t(rects) * 6 * inputs * 4);
  for (uint32_t r = 0; r < rects; ++r) {
    const float* v[3];
    for (int i = 0; i < 3; ++i) v[i] = &decoded[size_t(r * 3 + i) * inputs * 4];
    auto p = [&](int i) { return v[i] + position * 4; };
    auto dist = [&](int i, int j) {
      const float dx = p(i)[0] - p(j)[0], dy = p(i)[1] - p(j)[1];
      return dx * dx + dy * dy;
    };
    const float d01 = dist(0, 1), d12 = dist(1, 2), d20 = dist(2, 0);
    const int c = (d01 >= d12 && d01 >= d20) ? 2 : (d12 >= d20 ? 0 : 1);
    const int a = (c + 1) % 3, b = (c + 2) % 3;
    float* o = &out[size_t(r) * 6 * inputs * 4];
    const size_t vertex_floats = size_t(inputs) * 4;
    std::memcpy(o + 0 * vertex_floats, v[c], vertex_floats * 4);
    std::memcpy(o + 1 * vertex_floats, v[a], vertex_floats * 4);
    std::memcpy(o + 2 * vertex_floats, v[b], vertex_floats * 4);
    std::memcpy(o + 3 * vertex_floats, v[b], vertex_floats * 4);
    std::memcpy(o + 4 * vertex_floats, v[a], vertex_floats * 4);
    float* d = o + 5 * vertex_floats;
    for (uint32_t in = 0; in < inputs; ++in) {
      for (uint32_t comp = 0; comp < 4; ++comp) {
        const size_t i = size_t(in) * 4 + comp;
        // Packed raw words can't be added: the corner a's.
        d[i] = raw[in] ? v[a][i] : v[a][i] + v[b][i] - v[c][i];
      }
    }
  }
  std::memcpy(dest, out.data(), size_t(size));
  guest_draw_stats_.vertex_bytes += size;
  ++guest_draw_stats_.rect_fallback_draws;

  key.binding_count = 1;
  key.binding_strides[0] = stride;
  key.attribute_count = uint8_t(inputs);
  key.primitive_restart = 0;
  for (uint32_t a = 0; a < inputs; ++a) {
    auto& attr = key.attributes[a];
    attr.location = uint8_t(vs.vertex_inputs[a].location);
    attr.binding = 0;
    attr.format = uint32_t(vs.vertex_inputs[a].is_uint ? VK_FORMAT_R32G32B32A32_UINT
                                                       : VK_FORMAT_R32G32B32A32_SFLOAT);
    attr.offset = uint16_t(a * 16);
  }
  upload.binding_count = 1;
  upload.binding_buffers[0] = shader_interface_.ring_buffer();
  upload.binding_offsets[0] = offset;
  upload.indexed = false;
  upload.draw_count = rects * 6;
  upload.vertex_offset = 0;
  upload.vertex_index_base = 0;
  return DrawResult::kDrawn;
}

// --- Draw -------------------------------------------------------------------------

NativeCommandProcessor::DrawResult NativeCommandProcessor::DrawGuest(
    xenos::PrimitiveType prim_type, uint32_t index_count, IndexBufferInfo* index_buffer_info) {
  auto* vs = static_cast<MantraShader*>(active_vertex_shader());
  auto* ps = static_cast<MantraShader*>(active_pixel_shader());
  if (ps && !ps->module &&
      register_file_->Get<reg::RB_MODECONTROL>().edram_mode == xenos::EdramMode::kDepthOnly) {
    // Depth-only pass: the pixel shader's color is discarded (the driver
    // binds its untranslated fill shader here), so draw without one.
    ps = nullptr;
  }
  if (!vs || !vs->module || (ps && !ps->module)) {
    // Draws that write no color and no depth (the game's 1-vertex point
    // draws, memexport-only ones) lose nothing: not counted as missing.
    const auto depth = register_file_->Get<reg::RB_DEPTHCONTROL>();
    const bool writes = (*register_file_)[XE_GPU_REG_RB_COLOR_MASK] != 0 ||
                        (depth.z_enable && depth.z_write_enable) || depth.stencil_enable;
    ++(writes ? constant_stats_.no_translation : constant_stats_.no_translation_silent);
    return DrawResult::kSkipped;
  }
  if (!index_count) {
    return DrawResult::kSkipped;
  }
  {
    // Debug: MANTRA_SKIP_SHADERS=<hash>,<hash>... skips draws using any of
    // these vertex or pixel shaders (exact hashes, as traced).
    static const std::unordered_set<uint64_t> skip = [] {
      std::unordered_set<uint64_t> set;
      if (const char* env = std::getenv("MANTRA_SKIP_SHADERS")) {
        for (const char* at = env; *at;) {
          char* end;
          const uint64_t hash = std::strtoull(at, &end, 16);
          if (end == at) break;
          set.insert(hash);
          at = *end ? end + 1 : end;
        }
      }
      return set;
    }();
    if (!skip.empty() &&
        ((vs->cache_entry && skip.count(vs->cache_entry->exact_hash)) ||
         (ps && ps->cache_entry && skip.count(ps->cache_entry->exact_hash)))) {
      return DrawResult::kSkipped;
    }
  }
  const RegisterFile& regs = *register_file_;

  mantra::PipelineKey key;
  std::memset(&key, 0, sizeof(key));
  key.vertex_module = uint64_t(vs->module);
  key.pixel_module = ps ? uint64_t(ps->module) : 0;

  // Primitive type.
  bool restart_allowed = false;
  bool rect_fallback = false;
  switch (prim_type) {
    case xenos::PrimitiveType::kPointList: key.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case xenos::PrimitiveType::kLineList: key.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case xenos::PrimitiveType::kLineStrip:
    case xenos::PrimitiveType::kLineLoop:
      key.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
      restart_allowed = prim_type == xenos::PrimitiveType::kLineStrip;
      break;
    case xenos::PrimitiveType::kTriangleList:
    case xenos::PrimitiveType::kQuadList:
      key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      break;
    case xenos::PrimitiveType::kTriangleStrip:
    case xenos::PrimitiveType::kQuadStrip:
      key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      restart_allowed = true;
      break;
    case xenos::PrimitiveType::kTriangleFan:
    case xenos::PrimitiveType::kPolygon:
      key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
      restart_allowed = true;
      break;
    case xenos::PrimitiveType::kRectangleList:
      key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      if (draw_pipelines_.rect_lists_supported()) {
        key.rect_list = 1;
      } else {
        rect_fallback = true;  // expanded on the CPU (UploadRectListFallback)
      }
      break;
    default:
      ++guest_draw_stats_.skipped_primitive;
      MANTRA_WARN_ONCE("unsupported primitive type {}, skipping", uint32_t(prim_type));
      return DrawResult::kSkipped;
  }
  const bool polygonal = key.topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

  // Render targets.
  const auto depth_control = draw_util::GetNormalizedDepthControl(regs);
  const uint32_t color_mask =
      draw_util::GetNormalizedColorMask(regs, ps ? (ps->ps_outputs & 0xF) : 0);
  const bool use_depth = depth_control.z_enable || depth_control.stencil_enable;
  if (!regs.Get<reg::RB_SURFACE_INFO>().surface_pitch) {
    ++guest_draw_stats_.skipped_no_target;
    return DrawResult::kSkipped;
  }

  // Rasterizer.
  const auto mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  key.polygon_mode = VK_POLYGON_MODE_FILL;
  if (polygonal && !key.rect_list && !rect_fallback) {
    key.cull_mode = (mode.cull_front ? VK_CULL_MODE_FRONT_BIT : 0) |
                    (mode.cull_back ? VK_CULL_MODE_BACK_BIT : 0);
    key.front_face = mode.face ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    if (vulkan_device_->properties().fillModeNonSolid &&
        mode.poly_mode == xenos::PolygonModeEnable::kDualMode) {
      xenos::PolygonType type = xenos::PolygonType::kTriangles;
      if (!mode.cull_front) type = std::min(type, mode.polymode_front_ptype);
      if (!mode.cull_back) type = std::min(type, mode.polymode_back_ptype);
      if (type != xenos::PolygonType::kTriangles) key.polygon_mode = VK_POLYGON_MODE_LINE;
    }
  }
  float bias_slope = 0.0f, bias_constant = 0.0f;
  draw_util::GetPreferredFacePolygonOffset(regs, polygonal, bias_slope, bias_constant);
  key.depth_bias = (bias_slope != 0.0f || bias_constant != 0.0f) && use_depth;

  // Depth / stencil.
  if (use_depth) {
    key.depth_test = depth_control.z_enable;
    key.depth_write = depth_control.z_enable && depth_control.z_write_enable;
    key.depth_compare = uint8_t(depth_control.zfunc);  // same encoding as VkCompareOp
    key.stencil_test = depth_control.stencil_enable;
    if (key.stencil_test) {
      key.stencil_front[0] = uint8_t(depth_control.stencilfail);  // same as VkStencilOp
      key.stencil_front[1] = uint8_t(depth_control.stencilzpass);
      key.stencil_front[2] = uint8_t(depth_control.stencilzfail);
      key.stencil_front[3] = uint8_t(depth_control.stencilfunc);
      if (polygonal && depth_control.backface_enable) {
        key.stencil_back[0] = uint8_t(depth_control.stencilfail_bf);
        key.stencil_back[1] = uint8_t(depth_control.stencilzpass_bf);
        key.stencil_back[2] = uint8_t(depth_control.stencilzfail_bf);
        key.stencil_back[3] = uint8_t(depth_control.stencilfunc_bf);
      } else {
        std::memcpy(key.stencil_back, key.stencil_front, 4);
      }
    }
  }

  // Alpha test (XenosRecomp emulates "alpha >= reference" with clip()).
  const auto color_control = regs.Get<reg::RB_COLORCONTROL>();
  uint32_t spec_constants = 0;
  if (color_control.alpha_test_enable &&
      (color_control.alpha_func == xenos::CompareFunction::kGreater ||
       color_control.alpha_func == xenos::CompareFunction::kGreaterEqual)) {
    spec_constants |= 1u << 1;  // SPEC_CONSTANT_ALPHA_TEST
  } else if (color_control.alpha_test_enable &&
             color_control.alpha_func != xenos::CompareFunction::kAlways) {
    MANTRA_WARN_ONCE("alpha test function {} is not supported, ignoring",
                     uint32_t(color_control.alpha_func));
  }
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  key.alpha_to_coverage =
      color_control.alpha_to_mask_enable && surface_info.msaa_samples != xenos::MsaaSamples::k1X;

  // Geometry and constants go into the ring before rendering begins (a full
  // ring submits, which ends rendering). Retried once in a fresh submission.
  GeometryUpload upload;
  mantra::DrawConstantOffsets offsets;
  draw_util::ViewportInfo viewport;
  {
    const auto& props = vulkan_device_->properties();
    // origin_bottom_left negates Y: DXC's -fvk-invert-y negates it again.
    draw_util::GetHostViewportInfo(regs, 1, 1, true, props.maxViewportDimensions[0],
                                   props.maxViewportDimensions[1], true, depth_control, false,
                                   true, ps && (ps->ps_outputs & 0x10), viewport);
  }
  if (!viewport.xy_extent[0] || !viewport.xy_extent[1]) {
    ++guest_draw_stats_.skipped_viewport;
    return DrawResult::kSkipped;
  }
  // Textures first: loading them may record transfers and submit.
  TextureBindings textures;
  const mantra::Scale draw_rscale = DrawScaleUnits(color_mask);
  {
    PhaseNs phase{frame_timing_.phase_ns[0]};
    PrepareTextures(vs, ps, draw_rscale, textures);
  }
  VkDescriptorSet texture_set = VK_NULL_HANDLE;

  mantra::SharedConstants shared;
  std::copy_n(viewport.ndc_scale, 3, shared.ndc_scale);
  shared.pixel_scale_inv = float(mantra::kScaleOne) / float(draw_rscale.x);
  shared.pixel_scale_inv_y = float(mantra::kScaleOne) / float(draw_rscale.y);
  std::copy_n(viewport.ndc_offset, 3, shared.ndc_offset);
  {
    // Fetch results are scaled by 2^exp_adjust in the shader (mantraExpAdjust).
    uint32_t mask = 0;
    if (vs->cache_entry) mask |= vs->cache_entry->texture_slot_mask;
    if (ps && ps->cache_entry) mask |= ps->cache_entry->texture_slot_mask;
    while (mask) {
      const uint32_t slot = uint32_t(std::countr_zero(mask));
      mask &= mask - 1;
      shared.descriptor_indices[slot] =
          uint32_t(int32_t(regs.GetTextureFetch(slot).exp_adjust) + textures.exp_bias[slot]);
    }
  }
  for (const MantraShader::VertexInput& in : vs->vertex_inputs) {
    if (in.valid && in.remap && in.location < 32 &&
        !(shared.input_remap_mask & (1u << in.location))) {
      shared.input_remap_mask |= 1u << in.location;
      shared.input_remap[in.location >> 1] |= in.remap << ((in.location & 1) * 16);
    }
  }
  // (key.color_count is only filled by BeginDrawRendering, later.)
  for (uint32_t i = 0; i < 4; ++i) {
    const auto rt_format =
        regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[i]).color_format;
    if (((color_mask >> (i * 4)) & 0xF) && (rt_format == xenos::ColorRenderTargetFormat::k_16_16 ||
                                 rt_format == xenos::ColorRenderTargetFormat::k_16_16_16_16)) {
      shared.fixed16_output_mask |= 1u << i;
    }
    if (((color_mask >> (i * 4)) & 0xF) &&
        (rt_format == xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
         rt_format == xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16)) {
      shared.float7e3_output_mask |= 1u << i;
    }
  }
  bool uploaded = false;
  for (int attempt = 0; attempt < 2 && !uploaded; ++attempt) {
    if (!BeginCommands()) {
      draw_fail_reason_ = "commands";
      return DrawResult::kFailed;
    }
    const uint64_t submission = submission_current_;
    uint32_t attempt_spec = spec_constants;
    DrawResult geometry;
    {
      PhaseNs phase{frame_timing_.phase_ns[1]};
      geometry = rect_fallback
                     ? UploadRectListFallback(*vs, index_count, index_buffer_info, key, upload,
                                              attempt_spec)
                     : UploadGeometry(*vs, prim_type, index_count, index_buffer_info,
                                      restart_allowed, key, upload, attempt_spec);
    }
    if (geometry == DrawResult::kSkipped) {
      ++guest_draw_stats_.skipped_geometry;
      return geometry;
    }
    if (geometry == DrawResult::kFailed) {
      ++constant_stats_.ring_full;
      SubmitCommands();
      continue;
    }
    shared.vertex_index_base = upload.vertex_index_base;
    PhaseNs phase{frame_timing_.phase_ns[2]};
    if (!PrepareDrawConstants(vs, ps, offsets, shared)) {
      draw_fail_reason_ = "constants";
      return DrawResult::kFailed;
    }
    if (submission_current_ != submission) {
      continue;
    }
    texture_set = GetTextureSet(textures);
    if (!texture_set) {
      // The slot's descriptor pool is exhausted: start a new submission.
      SubmitCommands();
      continue;
    }
    key.spec_constants = attempt_spec;
    uploaded = true;
  }
  if (!uploaded) {
    draw_fail_reason_ = "upload";
    return DrawResult::kFailed;
  }

  // 2D drawn into the presentation target, placed again through the
  // viewport: with widescreen, for the wider screen (hud_layout.h); else a
  // movie's frame whose own black bars are removed, and the bars drawn over
  // it (movie_frame.h). Not 3D (depth tested) nor depth-only passes.
  // A widescreen movie's frame drawn just before: its sides blurred now,
  // before anything goes over it (hud_layout.h).
  hud_layout_.BeginDraw();
  if (!hud_layout_.PicturePending() && hud_layout_.SnapshotDue()) SnapshotScene();
  mantra::ViewTransform place;
  bool side_clear = false;  // widescreen placement ran: its side clear may be due
  // Stencil-only draws are included: Scaleform's masks (what clips a gauge's
  // fill, a menu's flames) must move with what they clip.
  const bool hud_draws = color_mask || depth_control.stencil_enable;
  // (By the guest's registers: decided before the draw's targets are bound.)
  const bool into_presentation =
      (!color_mask || (color_mask & 0xF)) &&
      render_targets_.IsPresentationAt(
          regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]).color_base,
          regs.Get<reg::RB_SURFACE_INFO>().surface_pitch);
  // 3D is depth tested; 2D may have depth on with "always" and no writes.
  const bool depth_tested =
      depth_control.z_enable &&
      (depth_control.z_write_enable || depth_control.zfunc != xenos::CompareFunction::kAlways);
  const bool widescreen = mantra::HudLayout::Active();
  const bool placed =
      widescreen ? (mantra::HudLayout::MoviePlaying() || mantra::HudLayout::EyecatchBlurred() ||
                     mantra::HudLayout::BackdropShown()) &&
                       hud_draws
                 : mantra::movie_frame::Active() && (color_mask & 0xF);
  if (placed && !depth_tested && into_presentation) {
    mantra::MemExportIndices indices;
    if (index_buffer_info) {
      indices.guest_base = index_buffer_info->guest_base;
      indices.count = index_buffer_info->count;
      indices.is_32bit = index_buffer_info->format == xenos::IndexFormat::kInt32;
      indices.endianness = index_buffer_info->endianness;
    }
    const float vp_offset[2] = {float(viewport.xy_offset[0]), float(viewport.xy_offset[1])};
    const float vp_extent[2] = {float(viewport.xy_extent[0]), float(viewport.xy_extent[1])};
    float bounds[4] = {};
    const float width = float(regs.Get<reg::RB_SURFACE_INFO>().surface_pitch);
    const float height = width * (720.0f / 1280.0f);
    if (mantra::DrawBounds(regs, *memory_, *vs, index_count,
                           index_buffer_info ? &indices : nullptr, viewport.ndc_scale,
                           viewport.ndc_offset, vp_offset, vp_extent, bounds)) {
      if (widescreen) {
        side_clear = true;
        place = hud_layout_.Place(bounds, width, height, draw_textures_ != 0,
                                  draw_resolved_texture_, draw_max_texture_, draw_texture_base_);
        if (hud_layout_.PictureSnapshotNow()) SnapshotScene();
        if (hud_layout_.SnapshotDue()) {  // a movie frame with blurred sides: its target
          const auto color_info =
              regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
          const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
          movie_target_ = {color_info.color_base, surface_info.surface_pitch,
                           surface_info.msaa_samples, color_info.color_format};
          hud_layout_.SetSnapshotDue();
        }
      } else {
        place = mantra::movie_frame::Place(bounds, width, height, draw_textures_ != 0,
                                           draw_max_texture_, draw_texture_base_);
      }
    }
    if (trace_current_draw_ && (widescreen || !place.Identity())) {
      MANTRA_FRAME_TRACE("  {} x*{}+{} y*{}+{} bounds {},{} - {},{}{}",
                         widescreen ? "hud" : "movie", place.sx, place.ox, place.sy, place.oy,
                         bounds[0], bounds[1], bounds[2], bounds[3],
                         draw_textures_ ? " textured" : "");
    }
  }

  // With widescreen: a card the game draws in the 3D over the whole 16:9
  // view (a cut-in, a "to be continued"; a 3x3 grid of quads, 16:9 picture),
  // and later the scene put into the presented target: its sides blurred
  // from it, as a movie's (hud_layout.h NoteCard).
  if (widescreen && !placed && (color_mask & 0xF) && draw_textures_) {
    const float tw = float(draw_max_texture_ >> 16), th = float(draw_max_texture_ & 0xFFFF);
    const bool picture_16_9 = tw >= 320.0f && std::abs(tw * 9.0f - th * 16.0f) <= tw * 0.2f;
    const float width = float(regs.Get<reg::RB_SURFACE_INFO>().surface_pitch);
    const float height = width * (720.0f / 1280.0f);
    if (picture_16_9 && index_count == 54 && depth_tested) {
      mantra::MemExportIndices indices;
      if (index_buffer_info) {
        indices.guest_base = index_buffer_info->guest_base;
        indices.count = index_buffer_info->count;
        indices.is_32bit = index_buffer_info->format == xenos::IndexFormat::kInt32;
        indices.endianness = index_buffer_info->endianness;
      }
      const float vp_offset[2] = {float(viewport.xy_offset[0]), float(viewport.xy_offset[1])};
      const float vp_extent[2] = {float(viewport.xy_extent[0]), float(viewport.xy_extent[1])};
      float bounds[4] = {};
      if (mantra::DrawBounds(regs, *memory_, *vs, index_count,
                             index_buffer_info ? &indices : nullptr, viewport.ndc_scale,
                             viewport.ndc_offset, vp_offset, vp_extent, bounds) &&
          hud_layout_.NoteCard(bounds, width, height) && trace_current_draw_) {
        MANTRA_FRAME_TRACE("  card bounds {},{} - {},{}", bounds[0], bounds[1], bounds[2],
                           bounds[3]);
      }
    } else if (picture_16_9 && into_presentation && !depth_tested &&
               tw * th >= width * height * 0.5f) {
      const auto color_info =
          regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
      const bool rgba8 = color_info.color_format == xenos::ColorRenderTargetFormat::k_8_8_8_8 ||
                         color_info.color_format == xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA;
      if (rgba8 && hud_layout_.ArmCard()) {
        const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
        movie_target_ = {color_info.color_base, surface_info.surface_pitch,
                         surface_info.msaa_samples, color_info.color_format};
        if (trace_current_draw_) MANTRA_FRAME_TRACE("  card: sides blurred after this draw");
      }
    }
  }

  // Rows the draw's scissor reaches, placed as set_viewport places it below
  // (the pass area must cover them: set_viewport clips to it). A widescreen
  // side clear covers the pass area: below it nothing is drawn or shown.
  uint32_t need_rows = 0;
  {
    draw_util::Scissor s;
    draw_util::GetScissor(regs, s);
    float top = float(s.offset[1]), bottom = float(s.offset[1] + s.extent[1]);
    if (!place.Identity()) {
      top = top * place.sy + place.oy;
      bottom = bottom * place.sy + place.oy;
    }
    need_rows = std::max(1u, uint32_t(std::max(0.0f, std::ceil(std::max(top, bottom)))));
  }

  VkCommandBuffer cmd = BeginCommands();
  VkRect2D render_area;
  bool have_target;
  {
    PhaseNs phase{frame_timing_.phase_ns[3]};
    have_target = BeginDrawRendering(cmd, color_mask, use_depth, key, render_area, need_rows);
  }
  if (!have_target) {
    ++guest_draw_stats_.skipped_no_target;
    return DrawResult::kSkipped;
  }

  // Blending (per color attachment).
  for (uint32_t i = 0; i < key.color_count; ++i) {
    auto& b = key.blend[i];
    b.write_mask = key.color_formats[i] ? uint8_t((color_mask >> (i * 4)) & 0xF) : 0;
    const auto blend =
        regs.Get<reg::RB_BLENDCONTROL>(reg::RB_BLENDCONTROL::rt_register_indices[i]);
    b.src_color = uint8_t(BlendFactor(blend.color_srcblend));
    b.dst_color = uint8_t(BlendFactor(blend.color_destblend));
    b.color_op = uint8_t(BlendOp(blend.color_comb_fcn));
    b.src_alpha = uint8_t(BlendFactor(blend.alpha_srcblend));
    b.dst_alpha = uint8_t(BlendFactor(blend.alpha_destblend));
    b.alpha_op = uint8_t(BlendOp(blend.alpha_comb_fcn));
    const bool overwrite = b.src_color == VK_BLEND_FACTOR_ONE &&
                           b.dst_color == VK_BLEND_FACTOR_ZERO && b.color_op == VK_BLEND_OP_ADD &&
                           b.src_alpha == VK_BLEND_FACTOR_ONE &&
                           b.dst_alpha == VK_BLEND_FACTOR_ZERO && b.alpha_op == VK_BLEND_OP_ADD;
    b.enable = b.write_mask && !overwrite && IsBlendable(VkFormat(key.color_formats[i]));
    if (!b.enable) {
      b.src_color = b.dst_color = b.color_op = b.src_alpha = b.dst_alpha = b.alpha_op = 0;
    }
    // Fixed-point 16-bit render targets: the pixel shader scales its output
    // by 1 / 32 (fixed16_output_mask), which source-alpha factors would see.
    if ((shared.fixed16_output_mask >> i) & 1 && b.enable &&
        (b.src_color == VK_BLEND_FACTOR_SRC_ALPHA || b.dst_color == VK_BLEND_FACTOR_SRC_ALPHA ||
         b.src_color == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ||
         b.dst_color == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA)) {
      MANTRA_WARN_ONCE("source-alpha blend on a fixed-point 16-bit target, alpha / 32");
    }
  }

  const size_t known_pipelines = draw_pipelines_.size();
  bool pending = false;
  VkPipeline pipeline;
  {
    PhaseNs phase{frame_timing_.phase_ns[4]};
    pipeline = draw_pipelines_.Get(key, &pending);
    if (pipeline && draw_pipelines_.size() != known_pipelines) {
      RecordPipeline(*vs, ps, key);
    }
  }
  if (pending) {
    // Building in the background; the draw is skipped until it's ready.
    ++guest_draw_stats_.skipped_pending_pipeline;
    return DrawResult::kSkipped;
  }
  if (!pipeline) {
    ++guest_draw_stats_.failed_pipeline;
    // Which shaders (the pipeline's own warning only knows its modules).
    static std::unordered_set<uint64_t> failed_logged;
    const uint64_t vs_hash = vs->ucode_data_hash(), ps_hash = ps ? ps->ucode_data_hash() : 0;
    if (failed_logged.size() < 64 && failed_logged.insert(vs_hash * 31 + ps_hash).second) {
      MANTRA_WARN("draws skipped: no pipeline for VS {:016X} PS {:016X}", vs_hash, ps_hash);
    }
    draw_fail_reason_ = "pipeline";
    return DrawResult::kFailed;
  }

  const auto& dfn = vulkan_device_->functions();
  dfn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
  shader_interface_.Bind(cmd, offsets, texture_set);

  // Viewport and scissor (inside the render area), for a placement.
  const float render_scale_x = float(rendering_.rscale.x) / float(mantra::kScaleOne);
  const float render_scale_y = float(rendering_.rscale.y) / float(mantra::kScaleOne);
  draw_util::Scissor guest_scissor;
  draw_util::GetScissor(regs, guest_scissor);
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  VkRect2D vk_scissor{};
  auto set_viewport = [&](const mantra::ViewTransform& t) {
    VkViewport vk_viewport;
    vk_viewport.x = (float(viewport.xy_offset[0]) * t.sx + t.ox) * render_scale_x;
    vk_viewport.y = (float(viewport.xy_offset[1]) * t.sy + t.oy) * render_scale_y;
    vk_viewport.width = float(viewport.xy_extent[0]) * t.sx * render_scale_x;
    vk_viewport.height = float(viewport.xy_extent[1]) * t.sy * render_scale_y;
    vk_viewport.minDepth = viewport.z_min;
    vk_viewport.maxDepth = viewport.z_max;
    dfn.vkCmdSetViewport(cmd, 0, 1, &vk_viewport);
    draw_util::Scissor scissor = guest_scissor;
    if (!t.Identity()) {
      // The scissor moves with the draw (masks clip what they clipped).
      const float sx0 = float(scissor.offset[0]) * t.sx + t.ox;
      const float sy0 = float(scissor.offset[1]) * t.sy + t.oy;
      const float sx1 = float(scissor.offset[0] + scissor.extent[0]) * t.sx + t.ox;
      const float sy1 = float(scissor.offset[1] + scissor.extent[1]) * t.sy + t.oy;
      scissor.offset[0] = uint32_t(std::max(0.0f, std::floor(sx0)));
      scissor.offset[1] = uint32_t(std::max(0.0f, std::floor(sy0)));
      scissor.extent[0] = uint32_t(std::max(0.0f, std::ceil(sx1) - float(scissor.offset[0])));
      scissor.extent[1] = uint32_t(std::max(0.0f, std::ceil(sy1) - float(scissor.offset[1])));
    }
    if (float band[4]; side_clear && hud_layout_.ClipBand(band)) {
      const uint32_t bx0 = uint32_t(std::max(0.0f, std::floor(band[0])));
      const uint32_t by0 = uint32_t(std::max(0.0f, std::floor(band[1])));
      const uint32_t bx1 = uint32_t(std::max(0.0f, std::ceil(band[2])));
      const uint32_t by1 = uint32_t(std::max(0.0f, std::ceil(band[3])));
      const uint32_t l = std::max(scissor.offset[0], bx0), t = std::max(scissor.offset[1], by0);
      const uint32_t r = std::min(scissor.offset[0] + scissor.extent[0], bx1);
      const uint32_t b = std::min(scissor.offset[1] + scissor.extent[1], by1);
      scissor.offset[0] = l;
      scissor.offset[1] = t;
      scissor.extent[0] = r > l ? r - l : 0;
      scissor.extent[1] = b > t ? b - t : 0;
    }
    x0 = std::min(scissor.offset[0], render_area.extent.width);
    y0 = std::min(scissor.offset[1], render_area.extent.height);
    x1 = std::min(scissor.offset[0] + scissor.extent[0], render_area.extent.width);
    y1 = std::min(scissor.offset[1] + scissor.extent[1], render_area.extent.height);
    if (x1 <= x0 || y1 <= y0) return false;
    vk_scissor =
        mantra::HostRect({{int32_t(x0), int32_t(y0)}, {x1 - x0, y1 - y0}}, rendering_.rscale);
    dfn.vkCmdSetScissor(cmd, 0, 1, &vk_scissor);
    return true;
  };
  if (!set_viewport(place)) {
    ++guest_draw_stats_.skipped_viewport;
    return DrawResult::kSkipped;
  }
  // Widescreen: a movie's frame, centred: its sides black (hud_layout.h).
  if (float band[4]; side_clear && hud_layout_.TakeSideClear(band)) {
    const float w = float(render_area.extent.width), h = float(render_area.extent.height);
    const float x0 = std::clamp(band[0], 0.0f, w), x1 = std::clamp(band[2], 0.0f, w);
    const float y0 = std::clamp(band[1], 0.0f, h), y1 = std::clamp(band[3], 0.0f, h);
    VkClearRect rects[4];
    uint32_t count = 0;
    auto add = [&](float l, float t, float r, float b) {
      const uint32_t il = uint32_t(std::floor(l)), it = uint32_t(std::floor(t));
      const uint32_t ir = uint32_t(std::ceil(r)), ib = uint32_t(std::ceil(b));
      if (ir <= il || ib <= it) return;
      rects[count] = {};
      rects[count].rect = mantra::HostRect({{int32_t(il), int32_t(it)}, {ir - il, ib - it}},
                                           rendering_.rscale);
      rects[count].layerCount = 1;
      ++count;
    };
    add(0.0f, 0.0f, x0, h);
    add(x1, 0.0f, w, h);
    add(x0, 0.0f, x1, y0);
    add(x0, y1, x1, h);
    VkClearAttachment clear = {};
    clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    clear.colorAttachment = 0;
    clear.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    if (count) dfn.vkCmdClearAttachments(cmd, 1, &clear, count, rects);
  }
  // Rows this draw can write (scissor, and the viewport plus a guard row for
  // wide points and lines), for the 7e3 <-> 32bpp conversions.
  {
    const float vp_bottom = float(viewport.xy_offset[1]) + float(viewport.xy_extent[1]);
    const uint32_t bottom =
        vp_bottom > 0.0f ? std::min<uint32_t>(y1, uint32_t(std::ceil(vp_bottom)) + 1) : y1;
    for (uint32_t i = 0; i < mantra::kMaxColorAttachments; ++i) {
      if (rendering_.color[i] && i < key.color_count && key.blend[i].write_mask) {
        rendering_.color[i]->NoteWritten(bottom);
      }
    }
  }

  // Depth bias, blend constants, stencil.
  const float constant_scale =
      render_targets_.depth_format() == VK_FORMAT_D24_UNORM_S8_UINT
          ? draw_util::kD3D10PolygonOffsetFactorUnorm24
          : draw_util::kD3D10PolygonOffsetFactorFloat24;
  dfn.vkCmdSetDepthBias(cmd, bias_constant * constant_scale, 0.0f,
                        bias_slope * xenos::kPolygonOffsetScaleSubpixelUnit);
  float blend_constants[4] = {
      regs.Get<float>(XE_GPU_REG_RB_BLEND_RED), regs.Get<float>(XE_GPU_REG_RB_BLEND_GREEN),
      regs.Get<float>(XE_GPU_REG_RB_BLEND_BLUE), regs.Get<float>(XE_GPU_REG_RB_BLEND_ALPHA)};
  dfn.vkCmdSetBlendConstants(cmd, blend_constants);
  const auto stencil_front = regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK);
  const auto stencil_back = regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF);
  const bool separate_back = polygonal && depth_control.backface_enable;
  const auto& back = separate_back ? stencil_back : stencil_front;
  dfn.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, stencil_front.stencilmask);
  dfn.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, back.stencilmask);
  dfn.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, stencil_front.stencilwritemask);
  dfn.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, back.stencilwritemask);
  dfn.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, stencil_front.stencilref);
  dfn.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, back.stencilref);

  if (trace_current_draw_) {
    MANTRA_FRAME_TRACE(
        "  state vp {},{} {}x{} z {}..{} ndc ({} {} {}) + ({} {} {}) scissor {},{}-{},{} "
        "area {}x{} cull {} front {} colormask {:X} depth t{} w{} f{} stencil {} ops {}/{}/{}/{} "
        "ref {} mask {} wmask {} a2c {} count {} vofs {} indexed {}",
        viewport.xy_offset[0], viewport.xy_offset[1], viewport.xy_extent[0],
        viewport.xy_extent[1], viewport.z_min, viewport.z_max, viewport.ndc_scale[0],
        viewport.ndc_scale[1], viewport.ndc_scale[2], viewport.ndc_offset[0],
        viewport.ndc_offset[1], viewport.ndc_offset[2], x0, y0, x1, y1,
        render_area.extent.width, render_area.extent.height, uint32_t(key.cull_mode),
        uint32_t(key.front_face), color_mask, uint32_t(key.depth_test),
        uint32_t(key.depth_write), uint32_t(key.depth_compare), uint32_t(key.stencil_test),
        key.stencil_front[0], key.stencil_front[1], key.stencil_front[2], key.stencil_front[3],
        uint32_t(stencil_front.stencilref), uint32_t(stencil_front.stencilmask),
        uint32_t(stencil_front.stencilwritemask), uint32_t(key.alpha_to_coverage),
        upload.draw_count, upload.vertex_offset, uint32_t(upload.indexed));
  }

  {
    Crumb crumb;
    crumb.kind = CrumbKind::kDraw;
    crumb.prim = uint8_t(prim_type);
    crumb.flags = (upload.indexed ? kCrumbIndexed : 0) | (rect_fallback ? kCrumbRectCpu : 0) |
                  (key.rect_list ? kCrumbRectGs : 0) | (use_depth ? kCrumbDepth : 0) |
                  (key.color_count && key.blend[0].enable ? kCrumbBlend : 0);
    crumb.textures = uint8_t(std::min(draw_textures_, 255u));
    crumb.count = upload.draw_count;
    crumb.vs = vs->ucode_data_hash();
    crumb.ps = ps ? ps->ucode_data_hash() : 0;
    const mantra::RenderTarget* rt = rendering_.color[0] ? rendering_.color[0] : rendering_.depth;
    crumb.base = rt ? rt->key.base_tiles : 0xFFFF;
    crumb.format = uint32_t(rendering_.color_format[0]);
    crumb.width = uint16_t(std::min(vk_scissor.extent.width, 0xFFFFu));
    crumb.height = uint16_t(std::min(vk_scissor.extent.height, 0xFFFFu));
    crumb.extra = draw_max_texture_;
    crumb.bytes = rect_fallback ? upload.draw_count * key.binding_strides[0] : 0;
    AddCrumb(crumb);
  }

  // Geometry.
  if (upload.binding_count) {
    dfn.vkCmdBindVertexBuffers(cmd, 0, upload.binding_count, upload.binding_buffers,
                               upload.binding_offsets);
  }
  if (upload.indexed) {
    dfn.vkCmdBindIndexBuffer(cmd, upload.index_buffer, upload.index_offset, upload.index_type);
    dfn.vkCmdDrawIndexed(cmd, upload.draw_count, 1, 0, upload.vertex_offset, 0);
  } else {
    dfn.vkCmdDraw(cmd, upload.draw_count, 1, 0, 0);
  }
  rendering_.vertices += upload.draw_count;
  ++guest_draw_stats_.drawn;
  return DrawResult::kDrawn;
}

}  // namespace rex::graphics::native
