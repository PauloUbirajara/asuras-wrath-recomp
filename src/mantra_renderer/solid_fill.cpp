// Interim draw path: the D3D driver's solid-fill program.
//
// D3D's Clear (and some letterbox/fill rects) is a 3-vertex rectangle-list
// draw with two inline programs: a 27-dword VS passing position and a
// per-vertex float4 color through, and the 9-dword PS `oC0 = interpolator0`.
// With no blending and depth test ALWAYS this is exactly a clear of the
// covered rectangle, so it is executed as one on the host render targets
// until the real draw path exists.
#include "mantra_log.h"
#include "native_command_processor.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/xenos.h>
#include <rex/system/xmemory.h>
#include <rex/ui/vulkan/device.h>
#include <xxhash.h>

namespace rex::graphics::native {

namespace {

constexpr uint64_t kSolidFillVs = 0x1E6883FCCDE1F688;
constexpr uint64_t kSolidFillPs = 0xA4A965C189287B99;

uint32_t VertexFormatComponents(xenos::VertexFormat format) {
  switch (format) {
    case xenos::VertexFormat::k_32_FLOAT: return 1;
    case xenos::VertexFormat::k_32_32_FLOAT: return 2;
    case xenos::VertexFormat::k_32_32_32_FLOAT: return 3;
    case xenos::VertexFormat::k_32_32_32_32_FLOAT: return 4;
    default: return 0;
  }
}

}  // namespace

NativeCommandProcessor::SolidFillResult NativeCommandProcessor::TrySolidFill(
    xenos::PrimitiveType prim_type, xenos::EdramMode edram_mode, uint32_t vertex_count,
    bool indexed) {
  // A rectangle list holds one rectangle per 3 vertices; D3D batches several
  // (e.g. two strips of a stencil clear) into one draw. Indexed lists are
  // taken as their first rectangle only.
  const uint32_t rects = indexed ? 1 : std::max<uint32_t>(1, vertex_count / 3);
  SolidFillResult result = SolidFillResult::kDone;
  for (uint32_t r = 0; r < rects; ++r) {
    const SolidFillResult rect_result = TrySolidFillRect(prim_type, edram_mode, r * 3);
    if (rect_result == SolidFillResult::kNotSolidFill) {
      return rect_result;
    }
    if (rect_result == SolidFillResult::kUnsupported) {
      result = rect_result;
    }
  }
  return result;
}

NativeCommandProcessor::SolidFillResult NativeCommandProcessor::TrySolidFillRect(
    xenos::PrimitiveType prim_type, xenos::EdramMode edram_mode, uint32_t first_vertex) {
  Shader* vs = active_vertex_shader();
  Shader* ps = active_pixel_shader();
  if (!vs || !ps || vs->ucode_data_hash() != kSolidFillVs ||
      ps->ucode_data_hash() != kSolidFillPs) {
    return SolidFillResult::kNotSolidFill;
  }
  if (prim_type != xenos::PrimitiveType::kRectangleList) {
    return SolidFillResult::kNotSolidFill;
  }
  const RegisterFile& regs = *register_file_;

  // Vertices: position and color, both float, in one binding.
  const auto& bindings = vs->vertex_bindings();
  if (bindings.size() != 1 || bindings[0].attributes.size() < 2) {
    MANTRA_WARN_ONCE("solid fill: unexpected vertex layout ({} bindings)", bindings.size());
    return SolidFillResult::kUnsupported;
  }
  const auto& binding = bindings[0];
  const auto& pos_attr = binding.attributes[0].fetch_instr.attributes;
  const auto& color_attr = binding.attributes[1].fetch_instr.attributes;
  const uint32_t pos_count = VertexFormatComponents(pos_attr.data_format);
  const uint32_t color_count = VertexFormatComponents(color_attr.data_format);
  const xenos::xe_gpu_vertex_fetch_t fetch = regs.GetVertexFetch(binding.fetch_constant);
  const uint32_t stride = binding.stride_words;
  if (pos_count < 2 || color_count != 4 || !stride ||
      fetch.type != xenos::FetchConstantType::kVertex) {
    MANTRA_WARN_ONCE("solid fill: unexpected vertex formats {} / {}", uint32_t(pos_attr.data_format),
                     uint32_t(color_attr.data_format));
    return SolidFillResult::kUnsupported;
  }
  const uint32_t* vertex_words =
      reinterpret_cast<const uint32_t*>(memory_->TranslatePhysical(fetch.address << 2));
  if (!vertex_words || stride * (first_vertex + 3) > fetch.size) {
    return SolidFillResult::kUnsupported;
  }
  auto read_float = [&](uint32_t vertex, int32_t offset, uint32_t component) {
    uint32_t bits = xenos::GpuSwap(vertex_words[(first_vertex + vertex) * stride + offset + component],
                                   fetch.endian);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
  };

  // Viewport transform (the VS passes the position through).
  const auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  auto reg_float = [&](uint32_t index) { return regs.Get<float>(index); };
  const float x_scale = vte.vport_x_scale_ena ? reg_float(XE_GPU_REG_PA_CL_VPORT_XSCALE) : 1.0f;
  const float x_offset = vte.vport_x_offset_ena ? reg_float(XE_GPU_REG_PA_CL_VPORT_XOFFSET) : 0.0f;
  const float y_scale = vte.vport_y_scale_ena ? reg_float(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
  const float y_offset = vte.vport_y_offset_ena ? reg_float(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
  const float z_scale = vte.vport_z_scale_ena ? reg_float(XE_GPU_REG_PA_CL_VPORT_ZSCALE) : 1.0f;
  const float z_offset = vte.vport_z_offset_ena ? reg_float(XE_GPU_REG_PA_CL_VPORT_ZOFFSET) : 0.0f;
  float x_min = INFINITY, y_min = INFINITY, x_max = -INFINITY, y_max = -INFINITY;
  for (uint32_t v = 0; v < 3; ++v) {
    const float x = read_float(v, pos_attr.offset, 0) * x_scale + x_offset;
    const float y = read_float(v, pos_attr.offset, 1) * y_scale + y_offset;
    x_min = std::min(x_min, x);
    x_max = std::max(x_max, x);
    y_min = std::min(y_min, y);
    y_max = std::max(y_max, y);
  }
  const float z = pos_count >= 3 ? read_float(0, pos_attr.offset, 2) * z_scale + z_offset : 0.0f;
  float color[4];
  for (uint32_t c = 0; c < 4; ++c) {
    color[c] = read_float(0, color_attr.offset, c);
  }

  // Pixel coverage (pixel centers at .5, or at .0 with the D3D9 convention).
  const float half_pixel =
      regs.Get<reg::PA_SU_VTX_CNTL>().pix_center == xenos::PixelCenter::kD3DZero ? 0.5f : 0.0f;
  int32_t x0 = int32_t(std::lround(x_min + half_pixel));
  int32_t y0 = int32_t(std::lround(y_min + half_pixel));
  int32_t x1 = int32_t(std::lround(x_max + half_pixel));
  int32_t y1 = int32_t(std::lround(y_max + half_pixel));
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    const auto window_offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    x0 += window_offset.window_x_offset;
    x1 += window_offset.window_x_offset;
    y0 += window_offset.window_y_offset;
    y1 += window_offset.window_y_offset;
  }
  draw_util::Scissor scissor;
  draw_util::GetScissor(regs, scissor, true);
  x0 = std::max(x0, int32_t(scissor.offset[0]));
  y0 = std::max(y0, int32_t(scissor.offset[1]));
  x1 = std::min(x1, int32_t(scissor.offset[0] + scissor.extent[0]));
  y1 = std::min(y1, int32_t(scissor.offset[1] + scissor.extent[1]));
  if (x1 <= x0 || y1 <= y0) {
    return SolidFillResult::kDone;
  }
  const VkRect2D rect = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};

  // Only a plain overwrite is a clear.
  const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
  const bool depth_test = depth_control.z_enable && depth_control.zfunc != xenos::CompareFunction::kAlways;
  const bool stencil_test =
      depth_control.stencil_enable && depth_control.stencilfunc != xenos::CompareFunction::kAlways;
  if (depth_test || stencil_test) {
    MANTRA_WARN_ONCE("solid fill with depth/stencil testing, skipping");
    return SolidFillResult::kUnsupported;
  }

  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  const uint32_t color_mask = regs.Get<reg::RB_COLOR_MASK>().value & 0xF;
  const bool write_depth = depth_control.z_enable && depth_control.z_write_enable;
  const bool write_stencil = depth_control.stencil_enable &&
                             depth_control.stencilzpass == xenos::StencilOp::kReplace &&
                             regs.Get<reg::RB_STENCILREFMASK>().stencilwritemask == 0xFF;
  static const bool tint = std::getenv("MANTRA_DEBUG_FILL_TINT") != nullptr;
  // A fill of the open pass's own targets is cleared inside it
  // (vkCmdClearAttachments) instead of ending the pass.
  mantra::RenderTarget* deferred_depth = nullptr;
  const bool in_pass = !tint && FillFitsOpenPass(edram_mode, color_mask, write_depth || write_stencil,
                                                 rect, &deferred_depth);
  if (!in_pass && gpu_profiler_.mode && rendering_.active) {
    gpu_profiler_.end_reason = tint ? "fill: tint" : fill_reject_;
  }
  VkCommandBuffer cmd = in_pass ? BeginCommands() : BeginNonDrawCommands();
  if (!cmd) {
    return SolidFillResult::kUnsupported;
  }
  const uint64_t frame = submission_current_;
  const bool defer_aliases = in_pass || mantra::RenderTargetPool::DeferAliasClears();
  struct InsideRendering {
    mantra::RenderTargetPool& pool;
    InsideRendering(mantra::RenderTargetPool& p, bool on) : pool(p) { pool.set_inside_rendering(on); }
    ~InsideRendering() { pool.set_inside_rendering(false); }
  } inside_rendering(render_targets_, in_pass);

  bool wrote = false;
  if (edram_mode == xenos::EdramMode::kColorDepth && color_mask) {
    const auto blend = regs.Get<reg::RB_BLENDCONTROL>(reg::RB_BLENDCONTROL::rt_register_indices[0]);
    const bool overwrite = blend.color_srcblend == xenos::BlendFactor::kOne &&
                           blend.color_destblend == xenos::BlendFactor::kZero &&
                           blend.color_comb_fcn == xenos::BlendOp::kAdd &&
                           blend.alpha_srcblend == xenos::BlendFactor::kOne &&
                           blend.alpha_destblend == xenos::BlendFactor::kZero &&
                           blend.alpha_comb_fcn == xenos::BlendOp::kAdd;
    if (!overwrite || color_mask != 0xF) {
      MANTRA_WARN_ONCE("solid fill with blending or a partial color mask (0x{:X}), skipping",
                       color_mask);
      ++draw_stats_.fills_skipped;
      return SolidFillResult::kUnsupported;
    }
    const auto color_info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
    if (mantra::RenderTarget* rt =
            in_pass ? rendering_.color[0]
                    : GetColorTarget(cmd, color_info.color_base, surface_info.surface_pitch,
                                     surface_info.msaa_samples, color_info.color_format, frame)) {
      const float bias = std::ldexp(1.0f, color_info.color_exp_bias);
      float value[4];
      for (uint32_t c = 0; c < 4; ++c) {
        value[c] = color[c] * bias;
      }
      // MANTRA_DEBUG_FILL_TINT=1: paint each fill with a color derived from
      // its target and rectangle, to make the fill -> resolve -> present
      // chain visible (the game's own clears are mostly black).
      if (tint) {
        const uint64_t h = XXH3_64bits(&rect, sizeof(rect)) ^ color_info.color_base;
        for (uint32_t c = 0; c < 3; ++c) {
          value[c] = 0.25f + 0.75f * float((h >> (c * 8)) & 0xFF) / 255.0f;
        }
        value[3] = 1.0f;
      }
      if (color_info.color_format == xenos::ColorRenderTargetFormat::k_16_16 ||
          color_info.color_format == xenos::ColorRenderTargetFormat::k_16_16_16_16) {
        for (float& v : value) v *= 1.0f / 32.0f;  // -32...32 in the host SNORM image
      }
      if (color_info.color_format == xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA) {
        for (uint32_t c = 0; c < 3; ++c) {
          value[c] = xenos::LinearToPWLGamma(std::clamp(value[c], 0.0f, 1.0f));
        }
      }
      if (in_pass) {
        VkClearValue clear = {};
        std::memcpy(clear.color.float32, value, sizeof(clear.color.float32));
        ClearInOpenPass(*rt, 0, VK_IMAGE_ASPECT_COLOR_BIT, rect, clear);
        render_targets_.MarkWritten(*rt, color_info.color_format);
      } else {
        render_targets_.ClearColorFloat(cmd, *rt, color_info.color_format, rect, value);
      }
      for (const auto& alias : render_targets_.Aliases(*rt, rect)) {
        render_targets_.ClearColorFloat(cmd, *alias.rt, color_info.color_format, alias.rect,
                                        value, defer_aliases);
        render_targets_.MarkWritten(*alias.rt, color_info.color_format);
      }
      uint64_t route = XXH3_64bits(value, sizeof(value)) ^ (uint64_t(color_info.color_base) << 1) ^
                       (uint64_t(surface_info.surface_pitch) << 13) ^
                       (uint64_t(color_info.color_format) << 29);
      if (FirstRoute(route)) {
        MANTRA_DEBUG("fill: rt base {} pitch {} fmt {} rect {},{} {}x{} color {:.3f} {:.3f} {:.3f} {:.3f}",
                    uint32_t(color_info.color_base), uint32_t(surface_info.surface_pitch),
                    uint32_t(color_info.color_format), x0, y0, x1 - x0, y1 - y0, value[0],
                    value[1], value[2], value[3]);
      }
      ++draw_stats_.fills_color;
      wrote = true;
    }
  }

  if (write_depth || write_stencil) {
    const auto depth_info = regs.Get<reg::RB_DEPTH_INFO>();
    if (mantra::RenderTarget* rt =
            in_pass ? (deferred_depth ? deferred_depth : rendering_.depth)
                    : render_targets_.GetDepth(cmd, depth_info.depth_base,
                                               surface_info.surface_pitch,
                                               surface_info.msaa_samples, frame)) {
      float depth = std::clamp(z, 0.0f, 1.0f);
      if (depth_info.depth_format == xenos::DepthRenderTargetFormat::kD24FS8) {
        depth *= 0.5f;  // [0, 2) guest range in [0, 1) host depth
      }
      const uint32_t stencil_ref = regs.Get<reg::RB_STENCILREFMASK>().stencilref;
      if (deferred_depth) {
        // Not in this pass: applied when the target is next looked up.
        render_targets_.ClearDepthStencil(cmd, *rt, rect, write_depth, depth, write_stencil,
                                          stencil_ref, true);
        rt->last_used_frame = frame;
        ++draw_stats_.fills_in_pass;
      } else if (in_pass) {
        VkClearValue clear = {};
        clear.depthStencil.depth = depth;
        clear.depthStencil.stencil = stencil_ref & 0xFF;
        ClearInOpenPass(*rt, 0,
                        (write_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                            (write_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0),
                        rect, clear);
        rt->last_used_frame = frame;
      } else {
        render_targets_.ClearDepthStencil(cmd, *rt, rect, write_depth, depth, write_stencil,
                                          stencil_ref);
      }
      for (const auto& alias : render_targets_.Aliases(*rt, rect)) {
        render_targets_.ClearDepthStencil(cmd, *alias.rt, alias.rect, write_depth, depth,
                                          write_stencil, stencil_ref,
                                          defer_aliases);
        // HUD passes below 100% render scale use the alias's native twin
        // (e.g. Scaleform mask stencil cleared at 4x / half pitch).
        if (mantra::RenderTarget* twin = render_targets_.DepthTwin(*alias.rt)) {
          render_targets_.ClearDepthStencil(cmd, *twin, alias.rect, write_depth, depth,
                                            write_stencil, stencil_ref,
                                            defer_aliases);
        }
      }
      // The native twin used by HUD passes (render scale with a native HUD).
      if (mantra::RenderTarget* twin = render_targets_.DepthTwin(*rt)) {
        render_targets_.ClearDepthStencil(cmd, *twin, rect, write_depth, depth, write_stencil,
                                          stencil_ref, defer_aliases);
      }
      // Depth and 32bpp color share EDRAM: a depth clear also overwrites the
      // color data in the same tiles. Games use that to fill color fast
      // (Asura's Wrath clears its shadow-attenuation buffer to white through
      // depth 1.0 / stencil 0xFF at the color buffer's base). Only full-word
      // clears, whose EDRAM value is known: (depth24 << 8) | stencil; and only
      // into a 32bpp target that already is the newest copy of its EDRAM:
      // clearing one whose 7e3 (64bpp) counterpart is newer would make the
      // whole stale image the newest, and the next 7e3 draw would convert
      // all of it, losing what the clear didn't cover.
      if (write_depth && write_stencil) {
        const float guest_depth = std::clamp(z, 0.0f, 1.0f);
        const uint32_t depth24 =
            depth_info.depth_format == xenos::DepthRenderTargetFormat::kD24FS8
                ? xenos::Float32To20e4(guest_depth, true)
                : uint32_t(std::lround(double(guest_depth) * 0xFFFFFF));
        const uint64_t word = (uint64_t(depth24 & 0xFFFFFF) << 8) | (stencil_ref & 0xFF);
        // 7e3 is 32bpp in EDRAM (same tile layout as depth) but hosted in the
        // 64bpp image: clear that one too when it holds 7e3. Asura's Wrath
        // clears its 7e3 render-to-texture scenes (the Deus window) this way.
        auto aliases = render_targets_.Aliases(*rt, rect, mantra::RtClass::kColor32);
        for (const auto& alias : render_targets_.Aliases(*rt, rect, mantra::RtClass::kColor64)) {
          if (mantra::RenderTargetPool::IsFloat7e3(alias.rt->last_format)) {
            aliases.push_back(alias);
          }
        }
        for (const auto& alias : aliases) {
          if (render_targets_.CounterpartIsNewer(*alias.rt)) {
            continue;
          }
          render_targets_.ClearColor(cmd, *alias.rt, alias.rt->last_format, alias.rect, word,
                                     defer_aliases);
          render_targets_.MarkWritten(*alias.rt, alias.rt->last_format);
          if (TracingThisFrame()) {
            MANTRA_FRAME_TRACE("fill depth -> color alias base {} pitch {} fmt {} rect {},{} {}x{} "
                        "word {:08X}",
                        alias.rt->key.base_tiles, alias.rt->key.pitch_px,
                        uint32_t(alias.rt->last_format), alias.rect.offset.x, alias.rect.offset.y,
                        alias.rect.extent.width, alias.rect.extent.height, uint32_t(word));
          }
        }
      }
      static std::atomic<uint32_t> logged{0};
      if (logged.fetch_add(1) < 8 || TracingThisFrame()) {
        MANTRA_DEBUG("fill depth: base {} pitch {} msaa {} rect {},{} {}x{} depth {} stencil {} "
                    "({}) aliases {}",
                    uint32_t(depth_info.depth_base), uint32_t(surface_info.surface_pitch),
                    uint32_t(surface_info.msaa_samples), x0, y0, x1 - x0, y1 - y0,
                    write_depth, write_stencil, stencil_ref,
                    render_targets_.Aliases(*rt, rect).size());
      }
      ++draw_stats_.fills_depth;
      wrote = true;
    }
  }
  if (!wrote) {
    ++draw_stats_.fills_skipped;
  }
  return SolidFillResult::kDone;
}

// Whether a solid fill only clears attachments of the open pass (same
// targets, same formats, inside its area) and its alias clears (deferred)
// touch none of them, so it can run as vkCmdClearAttachments in the pass.
// MANTRA_FILLS_IN_PASS=0 turns it off.
// A depth/stencil fill of another existing depth target (the shadow map
// while the scene pass is open) is deferred instead (`*deferred_depth`).
bool NativeCommandProcessor::FillFitsOpenPass(xenos::EdramMode edram_mode, uint32_t color_mask,
                                              bool depth_stencil, const VkRect2D& rect,
                                              mantra::RenderTarget** deferred_depth) {
  *deferred_depth = nullptr;
  static const bool enabled = [] {
    const char* env = std::getenv("MANTRA_FILLS_IN_PASS");
    return !env || *env != '0';
  }();
  const char*& why = fill_reject_;
  why = !enabled ? "fill: off" : "fill: no open pass";
  if (!enabled || !rendering_.active) {
    return false;
  }
  why = "fill: outside the pass area";
  const bool inside_area = rect.offset.x >= 0 && rect.offset.y >= 0 &&
                           rect.offset.x + rect.extent.width <= rendering_.area.extent.width &&
                           rect.offset.y + rect.extent.height <= rendering_.area.extent.height;
  const RegisterFile& regs = *register_file_;
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  const auto matches = [&](const mantra::RenderTarget* rt, uint32_t base, mantra::RtClass cls) {
    return rt && rt->key.base_tiles == (base & (xenos::kEdramTileCount - 1)) &&
           rt->key.pitch_px == surface_info.surface_pitch &&
           rt->key.msaa == surface_info.msaa_samples && rt->key.cls == cls &&
           rt->image.rscale == rendering_.rscale;
  };
  const auto attached = [&](const mantra::RenderTarget* rt) {
    if (!rt) return false;
    if (rt == rendering_.depth) return true;
    for (const mantra::RenderTarget* c : rendering_.color) {
      if (c == rt) return true;
    }
    return false;
  };
  const auto aliases_free = [&](const std::vector<mantra::RenderTargetPool::Alias>& aliases) {
    for (const auto& alias : aliases) {
      if (attached(alias.rt) || attached(render_targets_.DepthTwin(*alias.rt))) return false;
    }
    return true;
  };
  const bool color = edram_mode == xenos::EdramMode::kColorDepth && color_mask;
  if (color && !inside_area) {
    return false;
  }
  if (color) {
    const auto info = regs.Get<reg::RB_COLOR_INFO>(reg::RB_COLOR_INFO::rt_register_indices[0]);
    const mantra::RenderTarget* rt = rendering_.color[0];
    why = !matches(rt, info.color_base, mantra::RenderTargetPool::HostColorClass(info.color_format))
              ? "fill: other color target"
          : rt->last_format != info.color_format ? "fill: other color format"
                                                 : "fill: color alias attached";
    if (!matches(rt, info.color_base, mantra::RenderTargetPool::HostColorClass(info.color_format)) ||
        rendering_.color_format[0] != mantra::RenderTargetPool::HostColorFormat(info.color_format) ||
        rt->last_format != info.color_format ||
        !aliases_free(render_targets_.Aliases(*rt, rect))) {
      return false;
    }
  }
  if (depth_stencil) {
    const uint32_t depth_base = regs.Get<reg::RB_DEPTH_INFO>().depth_base;
    mantra::RenderTarget* rt = rendering_.depth;
    if (!matches(rt, depth_base, mantra::RtClass::kDepth)) {
      // Another depth target: deferred, if it exists and nothing of it is
      // in this pass (the color part, if any, must still fit the pass).
      rt = render_targets_.FindDepth(depth_base, surface_info.surface_pitch,
                                     surface_info.msaa_samples);
      if (!rt) {
        why = "fill: other depth target (new)";
        return false;
      }
      why = attached(rt) ? "fill: other depth target attached"
            : attached(render_targets_.DepthTwin(*rt)) ? "fill: other depth target's twin attached"
            : !aliases_free(render_targets_.Aliases(*rt, rect)) ? "fill: other depth target's depth alias attached"
            : !aliases_free(render_targets_.Aliases(*rt, rect, mantra::RtClass::kColor32))
                ? "fill: other depth target's 32bpp alias attached"
            : !aliases_free(render_targets_.Aliases(*rt, rect, mantra::RtClass::kColor64))
                ? "fill: other depth target's 64bpp alias attached"
                : nullptr;
      if (why) {
        return false;
      }
      *deferred_depth = rt;
      return true;
    }
    why = !inside_area ? "fill: outside the pass area" : "fill: depth alias attached";
    if (!inside_area || attached(render_targets_.DepthTwin(*rt)) ||
        !aliases_free(render_targets_.Aliases(*rt, rect)) ||
        !aliases_free(render_targets_.Aliases(*rt, rect, mantra::RtClass::kColor32)) ||
        !aliases_free(render_targets_.Aliases(*rt, rect, mantra::RtClass::kColor64))) {
      return false;
    }
  }
  return color || depth_stencil;
}

void NativeCommandProcessor::ClearInOpenPass(mantra::RenderTarget& rt, uint32_t color_index,
                                             VkImageAspectFlags aspects, const VkRect2D& rect,
                                             const VkClearValue& value) {
  rt.NoteWritten(uint32_t(rect.offset.y) + rect.extent.height);
  VkClearAttachment attachment = {};
  attachment.aspectMask = aspects;
  attachment.colorAttachment = color_index;
  attachment.clearValue = value;
  VkClearRect clear_rect = {};
  clear_rect.rect = mantra::HostRect(rect, rendering_.rscale);
  clear_rect.layerCount = 1;
  if (!clear_rect.rect.extent.width || !clear_rect.rect.extent.height) {
    return;
  }
  vulkan_device_->functions().vkCmdClearAttachments(CurrentSlot().command_buffer, 1, &attachment,
                                                    1, &clear_rect);
  ++draw_stats_.fills_in_pass;
}

}  // namespace rex::graphics::native
