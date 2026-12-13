#include "movie_frame.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>

#include <rex/graphics/format/ucode.h>
#include <rex/graphics/pipeline/shader/interpreter.h>
#include <rex/graphics/registers.h>
#include <rex/memory.h>
#include <rex/system/xmemory.h>

#include "mantra_log.h"

namespace mantra {
namespace {

namespace xenos = rex::graphics::xenos;
namespace ucode = rex::graphics::ucode;
using rex::graphics::ShaderInterpreter;

std::atomic<int> g_aspect{0};       // Aspect
std::atomic<bool> g_movie_zoom{false};
std::atomic<float> g_window_aspect{16.0f / 9.0f};

// The movie playing (mantra_set_movie): its size and the black bars encoded
// in it (a fraction of its height, top and bottom). The game copies its frames
// into textures of their own, so it's known by size, while it's decoding.
std::atomic<uint32_t> g_movie_size{0};  // width << 16 | height
std::atomic<float> g_movie_bars{0.0f};
std::atomic<int64_t> g_movie_time{0};  // steady clock, ns, when last set

// The frames' textures (renderer thread): a paused movie's frame is still
// drawn, though nothing is decoded; held while it is.
// Counted in frames, not time: opening the pause menu stalls a while.
uint32_t g_held[4] = {};
uint32_t g_held_next = 0;
uint32_t g_frame = 1;       // presented frames (FrameEnded)
uint32_t g_held_frame = 0;  // when one was last drawn
constexpr int64_t kStale = 250'000'000;
constexpr uint32_t kHeldFrames = 4;

int64_t Now() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
bool Decoding(int64_t now) { return now - g_movie_time.load(std::memory_order_relaxed) <= kStale; }
bool Held() { return g_held_frame && g_frame - g_held_frame <= kHeldFrames; }

// The bars of the movie decoding or paused on screen.
float CurrentBars() {
  const int64_t now = Now();
  return Decoding(now) || Held() ? g_movie_bars.load(std::memory_order_relaxed) : 0.0f;
}

// The vertex shader's position output.
class PositionSink : public ShaderInterpreter::ExportSink {
 public:
  void Export(ucode::ExportRegister reg, const float* value, uint32_t mask) override {
    if (reg != ucode::ExportRegister::kVSPosition) return;
    for (int i = 0; i < 4; ++i) {
      if (mask & (1u << i)) position[i] = value[i];
    }
    written = true;
  }
  float position[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  bool written = false;
};

// Vertices whose bounds stand for the draw's (evenly spread over long ones:
// text is drawn left to right, quad after quad).
constexpr uint32_t kSamples = 32;

}  // namespace

bool DrawBounds(const rex::graphics::RegisterFile& regs, rex::memory::Memory& memory,
                const rex::graphics::Shader& vs, uint32_t index_count,
                const MemExportIndices* index_buffer, const float ndc_scale[3],
                const float ndc_offset[3], const float viewport_offset[2],
                const float viewport_extent[2], float out[4]) {
  if (!index_count || !ShaderInterpreter::CanInterpretShader(vs)) return false;
  const uint32_t index_offset = regs[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET];
  const uint32_t min_index = regs[rex::graphics::XE_GPU_REG_VGT_MIN_VTX_INDX];
  const uint32_t max_index = regs[rex::graphics::XE_GPU_REG_VGT_MAX_VTX_INDX];
  const uint8_t* indices = nullptr;
  if (index_buffer) {
    indices = memory.TranslatePhysical<const uint8_t*>(index_buffer->guest_base);
    if (!indices) return false;
    index_count = std::min<uint32_t>(index_count, index_buffer->count);
    if (!index_count) return false;
  }
  auto vertex_at = [&](uint32_t i) {
    uint32_t vertex_index = i;
    if (indices) {
      if (!index_buffer->is_32bit) {
        uint16_t v;
        std::memcpy(&v, indices + 2 * i, 2);
        vertex_index = xenos::GpuSwap(uint32_t(v), index_buffer->endianness);
      } else {
        uint32_t v;
        std::memcpy(&v, indices + 4 * i, 4);
        vertex_index = xenos::GpuSwap(v, index_buffer->endianness);
      }
      vertex_index &= 0xFFFFFF;
    }
    return std::min(max_index, std::max(min_index, (vertex_index + index_offset) & 0xFFFFFF));
  };

  ShaderInterpreter interpreter(regs, memory);
  interpreter.SetShader(vs);
  PositionSink sink;
  interpreter.SetExportSink(&sink);
  float x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  const uint32_t samples = std::min(index_count, kSamples);
  for (uint32_t s = 0; s < samples; ++s) {
    // The first and last vertices always; the rest spread evenly.
    const uint32_t i = samples == 1 ? 0 : uint32_t(uint64_t(s) * (index_count - 1) / (samples - 1));
    float* r = interpreter.temp_registers();
    r[0] = float(vertex_at(i));
    r[1] = r[2] = r[3] = 0.0f;
    sink.written = false;
    interpreter.Execute();
    if (!sink.written) return false;
    const float w = sink.position[3];
    if (!(w > 0.0f) || !std::isfinite(w)) return false;
    const float nx = sink.position[0] / w * ndc_scale[0] + ndc_offset[0];
    const float ny = sink.position[1] / w * ndc_scale[1] + ndc_offset[1];
    if (!std::isfinite(nx) || !std::isfinite(ny)) return false;
    // As the host maps them (-fvk-invert-y: guest +Y is up).
    const float px = viewport_offset[0] + (nx + 1.0f) * 0.5f * viewport_extent[0];
    const float py = viewport_offset[1] + (1.0f - ny) * 0.5f * viewport_extent[1];
    x0 = std::min(x0, px);
    x1 = std::max(x1, px);
    y0 = std::min(y0, py);
    y1 = std::max(y1, py);
  }
  out[0] = x0;
  out[1] = y0;
  out[2] = x1;
  out[3] = y1;
  return true;
}

Aspect PresentAspect() { return Aspect(g_aspect.load(std::memory_order_relaxed)); }
float WindowAspect() { return g_window_aspect.load(std::memory_order_relaxed); }
bool MovieZoom() { return g_movie_zoom.load(std::memory_order_relaxed); }

bool MovieOnScreen() { return Decoding(Now()) || Held(); }

bool IsMovieFrame(uint32_t size, uint32_t texture) {
  if (!size || size != g_movie_size.load(std::memory_order_relaxed)) return false;
  const int64_t now = Now();
  bool held = false;
  for (uint32_t t : g_held) held |= texture && t == texture;
  if (Decoding(now)) {
    if (texture && !held) g_held[g_held_next++ % std::size(g_held)] = texture;
  } else if (!held || !Held()) {
    return false;  // stopped (ended, or paused and gone from the screen)
  }
  if (texture) g_held_frame = g_frame;
  return true;
}

float MovieBars(uint32_t size, uint32_t texture) {
  const float bars = g_movie_bars.load(std::memory_order_relaxed);
  return bars > 0.0f && IsMovieFrame(size, texture) ? bars : 0.0f;
}

namespace movie_frame {

void FrameEnded() { ++g_frame; }

bool Active() {
  // Widescreen places the 2D itself (its menus-and-movies option included).
  return MovieZoom() && PresentAspect() != Aspect::kWidescreen &&
         CurrentBars() > 0.0f;
}

ViewTransform Place(const float bounds[4], float width, float height, bool textured,
                    uint32_t texture_size, uint32_t texture) {
  ViewTransform t;
  const float bars = CurrentBars();
  if (bars <= 0.0f || width <= 0.0f || height <= 0.0f) return t;
  const float w = bounds[2] - bounds[0], h = bounds[3] - bounds[1];
  const bool wide = w >= width * 0.9f, tall = h >= height * 0.9f;
  const bool at_top_bottom = bounds[1] <= height * 0.01f || bounds[3] >= height * 0.99f;
  // The movie's frame, or the bars the game draws over it (untextured,
  // across the width, against the top or bottom).
  const bool frame = textured && wide && tall && MovieBars(texture_size, texture) > 0.0f;
  const bool drawn_bar = !textured && wide && !tall && at_top_bottom;
  if (!frame && !drawn_bar) return t;
  const float picture = 1.0f - 2.0f * bars;  // of the frame's height
  float zx = 1.0f, zy = 1.0f;
  switch (PresentAspect()) {
    case Aspect::kStretch:
      zy = 1.0f / picture;
      break;
    case Aspect::kFill: {
      // A wider window shows only its shape of the frame (top and bottom cut).
      constexpr float kFrame = 16.0f / 9.0f;
      const float shown = std::min(1.0f, kFrame / WindowAspect());
      zx = zy = std::max(1.0f, shown / picture);
      break;
    }
    default:
      zx = zy = 1.0f / picture;
      break;
  }
  t.sx = zx;
  t.ox = width * 0.5f * (1.0f - zx);
  t.sy = zy;
  t.oy = height * 0.5f * (1.0f - zy);
  return t;
}

}  // namespace movie_frame

void PresentedSize(uint32_t width, uint32_t height, uint32_t* out_width, uint32_t* out_height) {
  *out_width = width;
  *out_height = height;
  const Aspect aspect = PresentAspect();
  if (aspect != Aspect::kStretch && aspect != Aspect::kWidescreen) return;
  const float window = WindowAspect(), frame = float(width) / float(height);
  if (!(window > 0.0f) || !width || !height) return;
  if (window > frame) {
    *out_width = uint32_t(std::lround(height * window));
  } else {
    *out_height = uint32_t(std::lround(width / window));
  }
}

}  // namespace mantra

void mantra_set_movie(int width, int height, double bars) {
  mantra::g_movie_size.store((uint32_t(std::clamp(width, 0, 0xFFFF)) << 16) |
                                 uint32_t(std::clamp(height, 0, 0xFFFF)),
                             std::memory_order_relaxed);
  mantra::g_movie_bars.store(float(std::clamp(bars, 0.0, 0.3)), std::memory_order_relaxed);
  mantra::g_movie_time.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                             std::memory_order_relaxed);
}

void mantra_set_presentation(int aspect, int movie_zoom, double window_aspect) {
  const int a = std::clamp(aspect, 0, 3);
  const float shape =
      window_aspect > 0.1 && window_aspect < 10.0 ? float(window_aspect) : 16.0f / 9.0f;
  mantra::g_window_aspect.store(shape, std::memory_order_relaxed);
  bool changed = mantra::g_aspect.exchange(a) != a;
  changed |= mantra::g_movie_zoom.exchange(movie_zoom != 0) != (movie_zoom != 0);
  if (changed) {
    static const char* const kAspects[] = {"fit", "fill", "stretch", "widescreen"};
    MANTRA_INFO("presentation: {}, movies' own black bars {}", kAspects[a],
                movie_zoom ? "zoomed away" : "kept");
  }
}
