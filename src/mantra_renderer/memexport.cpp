#include "memexport.h"
#include "worker_pool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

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
namespace reg = rex::graphics::reg;
using rex::graphics::ShaderInterpreter;

uint32_t FloatBits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

// Float -> fixed point by the Direct3D rules (Xenia's memexport packing).
uint32_t ToFixed(float v, uint32_t width, bool is_signed, bool is_norm) {
  if (std::isnan(v)) v = 0.0f;
  if (is_signed) {
    const float max = float((1u << (width - 1)) - 1);
    if (is_norm) v = std::clamp(v, -1.0f, 1.0f) * max;
    v += v < 0.0f ? -0.5f : 0.5f;
    const float lo = -float(1u << (width - 1));
    return uint32_t(int32_t(std::clamp(v, lo, max)));
  }
  const float max = float((width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1));
  if (is_norm) v = std::clamp(v, 0.0f, 1.0f) * max;
  v += 0.5f;
  return uint32_t(std::clamp(v, 0.0f, max));
}

uint16_t ToHalf(float f) {
  // IEEE float -> half, round to nearest even (as packHalf2x16).
  uint32_t x = FloatBits(f);
  const uint32_t sign = (x >> 16) & 0x8000;
  x &= 0x7FFFFFFF;
  if (x >= 0x7F800000) return uint16_t(sign | (x > 0x7F800000 ? 0x7E00 : 0x7C00));
  if (x < 0x38800000) {  // half denormal or zero
    if (x < 0x33000000) return uint16_t(sign);
    const uint32_t shift = 126 - (x >> 23);
    const uint32_t m = (x & 0x7FFFFF) | 0x800000;
    uint32_t r = m >> shift;
    const uint32_t rem = m & ((1u << shift) - 1), halfway = 1u << (shift - 1);
    if (rem > halfway || (rem == halfway && (r & 1))) ++r;
    return uint16_t(sign | r);
  }
  x -= 0x38000000;
  x += 0xFFF + ((x >> 13) & 1);
  if (x >= (0x7C00u << 13)) return uint16_t(sign | 0x7C00);
  return uint16_t(sign | (x >> 13));
}

uint32_t Swap32(uint32_t v, xenos::Endian128 endian) {
  switch (endian) {
    case xenos::Endian128::k8in16:
      return ((v & 0x00FF00FF) << 8) | ((v >> 8) & 0x00FF00FF);
    case xenos::Endian128::k8in32:
      return __builtin_bswap32(v);
    case xenos::Endian128::k16in32:
      return (v << 16) | (v >> 16);
    default:
      return v;
  }
}

class Sink : public ShaderInterpreter::ExportSink {
 public:
  Sink(rex::memory::Memory& memory, MemExportStats& stats, MemExportWritten written,
       void* context)
      : memory_(memory), stats_(stats), written_(written), context_(context) {}

  void AllocExport(ucode::AllocType, uint32_t) override { Flush(); }
  void Export(ucode::ExportRegister reg, const float* value, uint32_t mask) override {
    const uint32_t r = uint32_t(reg);
    if (r == uint32_t(ucode::ExportRegister::kExportAddress)) {
      Flush();
      for (int i = 0; i < 4; ++i) {
        if (mask & (1u << i)) eA_[i] = FloatBits(value[i]);
      }
      has_eA_ = true;
    } else if (r >= uint32_t(ucode::ExportRegister::kExportData0) &&
               r < uint32_t(ucode::ExportRegister::kExportData0) + ucode::kMaxMemExportElementCount) {
      const uint32_t i = r - uint32_t(ucode::ExportRegister::kExportData0);
      std::memcpy(eM_[i], value, sizeof(eM_[i]));
      written_mask_ |= uint8_t(1u << i);
    }
  }
  void Flush();
  bool bad_format = false;

 private:
  rex::memory::Memory& memory_;
  MemExportStats& stats_;
  MemExportWritten written_;
  void* context_;
  uint32_t eA_[4] = {};
  bool has_eA_ = false;
  float eM_[ucode::kMaxMemExportElementCount][4] = {};
  uint8_t written_mask_ = 0;
};

void Sink::Flush() {
  const uint8_t mask = written_mask_;
  written_mask_ = 0;
  if (!mask || !has_eA_) return;
  // The address must have the stream constant's sign/exponent markers.
  if ((eA_[0] >> 30) != 0x1 || (eA_[1] >> 23) != 0x96 || (eA_[2] >> 23) != 0x96 ||
      (eA_[3] >> 23) != 0x96) {
    return;
  }
  const uint32_t info = eA_[2];
  const auto endian = xenos::Endian128(info & 7);
  const auto format = xenos::ColorFormat((info >> 8) & 63);
  const bool is_signed = (info >> 16) & 1;
  const bool is_norm = !((info >> 17) & 1);
  const bool swap_rb = (info >> 19) & 1;
  const uint32_t eM0_index = eA_[1] & 0x7FFFFF;
  const uint32_t index_count = eA_[3] & 0x7FFFFF;
  const uint32_t base = eA_[0] << 2;

  for (uint32_t e = 0; e < ucode::kMaxMemExportElementCount; ++e) {
    if (!(mask & (1u << e))) continue;
    const uint32_t index = eM0_index + e;
    if (index >= index_count) continue;
    float v[4];
    std::memcpy(v, eM_[e], sizeof(v));
    if (swap_rb) std::swap(v[0], v[2]);
    uint32_t packed[4] = {};
    uint32_t size_log2 = 2;
    auto pack = [&](std::initializer_list<uint32_t> widths) {
      uint32_t offset = 0, c = 0;
      for (uint32_t w : widths) {
        packed[0] |= (ToFixed(v[c++], w, is_signed, is_norm) & ((w >= 32) ? ~0u : (1u << w) - 1))
                     << offset;
        offset += w;
      }
      size_log2 = offset == 8 ? 0 : offset == 16 ? 1 : 2;
    };
    switch (format) {
      case xenos::ColorFormat::k_8:
      case xenos::ColorFormat::k_8_A:
      case xenos::ColorFormat::k_8_B: pack({8}); break;
      case xenos::ColorFormat::k_1_5_5_5: pack({5, 5, 5, 1}); break;
      case xenos::ColorFormat::k_5_6_5: pack({5, 6, 5}); break;
      case xenos::ColorFormat::k_6_5_5: pack({5, 5, 6}); break;
      case xenos::ColorFormat::k_8_8_8_8:
      case xenos::ColorFormat::k_8_8_8_8_A:
      case xenos::ColorFormat::k_8_8_8_8_AS_16_16_16_16: pack({8, 8, 8, 8}); break;
      case xenos::ColorFormat::k_2_10_10_10:
      case xenos::ColorFormat::k_2_10_10_10_AS_16_16_16_16: pack({10, 10, 10, 2}); break;
      case xenos::ColorFormat::k_8_8: pack({8, 8}); break;
      case xenos::ColorFormat::k_4_4_4_4: pack({4, 4, 4, 4}); break;
      case xenos::ColorFormat::k_10_11_11:
      case xenos::ColorFormat::k_10_11_11_AS_16_16_16_16: pack({11, 11, 10}); break;
      case xenos::ColorFormat::k_11_11_10:
      case xenos::ColorFormat::k_11_11_10_AS_16_16_16_16: pack({10, 11, 11}); break;
      case xenos::ColorFormat::k_16: pack({16}); break;
      case xenos::ColorFormat::k_16_16: pack({16, 16}); break;
      case xenos::ColorFormat::k_16_16_16_16:
        for (int c = 0; c < 4; ++c) {
          packed[c >> 1] |= (ToFixed(v[c], 16, is_signed, is_norm) & 0xFFFF) << (16 * (c & 1));
        }
        size_log2 = 3;
        break;
      case xenos::ColorFormat::k_16_FLOAT:
        packed[0] = ToHalf(v[0]);
        size_log2 = 1;
        break;
      case xenos::ColorFormat::k_16_16_FLOAT:
        packed[0] = ToHalf(v[0]) | (uint32_t(ToHalf(v[1])) << 16);
        break;
      case xenos::ColorFormat::k_16_16_16_16_FLOAT:
        packed[0] = ToHalf(v[0]) | (uint32_t(ToHalf(v[1])) << 16);
        packed[1] = ToHalf(v[2]) | (uint32_t(ToHalf(v[3])) << 16);
        size_log2 = 3;
        break;
      case xenos::ColorFormat::k_32_FLOAT:
        packed[0] = FloatBits(v[0]);
        break;
      case xenos::ColorFormat::k_32_32_FLOAT:
        packed[0] = FloatBits(v[0]);
        packed[1] = FloatBits(v[1]);
        size_log2 = 3;
        break;
      case xenos::ColorFormat::k_32_32_32_32_FLOAT:
        for (int c = 0; c < 4; ++c) packed[c] = FloatBits(v[c]);
        size_log2 = 4;
        break;
      default:
        bad_format = true;
        return;
    }
    // 128-bit endian swap: 8-in-64 / 8-in-128 swap dwords, then 8-in-32.
    xenos::Endian128 e32 = endian;
    if (endian == xenos::Endian128::k8in64) {
      std::swap(packed[0], packed[1]);
      std::swap(packed[2], packed[3]);
      e32 = xenos::Endian128::k8in32;
    } else if (endian == xenos::Endian128::k8in128) {
      std::swap(packed[0], packed[3]);
      std::swap(packed[1], packed[2]);
      e32 = xenos::Endian128::k8in32;
    }
    for (uint32_t& p : packed) p = Swap32(p, e32);

    const uint32_t size = 1u << size_log2;
    const uint32_t address = (base + (index << size_log2)) & 0x1FFFFFFF;
    auto* dest = memory_.TranslatePhysical<uint8_t*>(address);
    if (!dest) continue;
    // Host little-endian dwords, as the GPU's stores; a sub-dword element
    // is in the low bits of packed[0].
    std::memcpy(dest, packed, size);
    written_(context_, address, size);
    ++stats_.elements;
    stats_.bytes += size;
  }
}


// The memexport shader Asura's Wrath (UE3) runs as a GPU memcpy, thousands
// of draws a second in big scenes:
//   vfetch_full r8.yxwz, r0.x, vf0, FMT_16_16_16_16, Stride=16, integer
//   vfetch_mini r7..r1.yxwz at dword offsets 2..14
//   alloc export, mad eA, r0.xxxx, c255.xyxx, c6; max eM0..eM3, r8..r5
//   alloc export, mad eA (index + c255.z); max eM0..eM3, r4..r1
// 64 bytes per vertex, unchanged: unsigned 16-bit integers survive the float
// round trip and k_16_16_16_16 packing. The interpreter took up to 210 ms of
// a frame on phones; CopyDraw writes the same bytes directly.
// MANTRA_MEMEXPORT_VERIFY=1 runs both and logs any byte that differs.
constexpr uint64_t kCopyShaderHash = 0x896985CCFAF3C47Aull;

// The eA of each of a vertex's two exports, nothing written.
class ProbeSink : public ShaderInterpreter::ExportSink {
 public:
  void Export(ucode::ExportRegister reg, const float* value, uint32_t mask) override {
    if (reg != ucode::ExportRegister::kExportAddress || count >= 2) return;
    for (int i = 0; i < 4; ++i) eA[count][i] = (mask & (1u << i)) ? FloatBits(value[i]) : 0;
    ++count;
  }
  uint32_t eA[2][4] = {};
  uint32_t count = 0;
};

// Calls emit(address, dword0, dword1) for every element the shader would
// export, in the same order. False (nothing emitted): not this shader, or
// its constants aren't a plain linear copy; the interpreter runs it then.
template <typename VertexAt, typename Emit>
bool CopyDraw(const rex::graphics::RegisterFile& regs, rex::memory::Memory& memory,
              const rex::graphics::Shader& vs, uint32_t count, VertexAt&& vertex_at,
              Emit&& emit) {
  if (vs.ucode_data_hash() != kCopyShaderHash || !count) return false;
  // The export addresses: eA from the interpreter at a few vertices; the
  // element index must be linear in the vertex, everything else constant.
  ShaderInterpreter interpreter(regs, memory);
  interpreter.SetShader(vs);
  ProbeSink probe;
  interpreter.SetExportSink(&probe);
  auto eA_at = [&](uint32_t v, uint32_t (&out)[2][4]) {
    probe.count = 0;
    float* r = interpreter.temp_registers();
    r[0] = float(vertex_at(v));
    r[1] = r[2] = r[3] = 0.0f;
    interpreter.Execute();
    std::memcpy(out, probe.eA, sizeof(out));
    return probe.count == 2;
  };
  uint32_t first[2][4], second[2][4];
  if (!eA_at(0, first) || !eA_at(count > 1 ? 1 : 0, second)) return false;
  const uint32_t base_bits = first[0][0], info = first[0][2], count_bits = first[0][3];
  if ((base_bits >> 30) != 0x1 || (first[0][1] >> 23) != 0x96 || (info >> 23) != 0x96 ||
      (count_bits >> 23) != 0x96) {
    return false;
  }
  const auto format = xenos::ColorFormat((info >> 8) & 63);
  const bool is_signed = (info >> 16) & 1, is_norm = !((info >> 17) & 1);
  if (format != xenos::ColorFormat::k_16_16_16_16 || is_signed || is_norm) return false;
  uint32_t start[2], step[2];
  for (int g = 0; g < 2; ++g) {
    start[g] = first[g][1] & 0x7FFFFF;
    step[g] = (second[g][1] & 0x7FFFFF) - start[g];
  }
  for (uint32_t v : {count / 2, count - 1}) {
    uint32_t eA[2][4];
    if (!eA_at(v, eA)) return false;
    for (int g = 0; g < 2; ++g) {
      if (eA[g][0] != base_bits || eA[g][2] != info || eA[g][3] != count_bits ||
          (eA[g][1] >> 23) != 0x96 || (eA[g][1] & 0x7FFFFF) != start[g] + v * step[g]) {
        return false;
      }
    }
  }
  const auto endian = xenos::Endian128(info & 7);
  const bool swap_rb = (info >> 19) & 1;
  const uint32_t base = base_bits << 2, index_count = count_bits & 0x7FFFFF;
  // "vf0" in the disassembly is fetch constant 95 (it counts down).
  const auto& bindings = vs.vertex_bindings();
  if (bindings.size() != 1 || bindings[0].stride_words != 16) return false;
  const auto fetch = regs.GetVertexFetch(bindings[0].fetch_constant);
  const auto* membase = reinterpret_cast<const uint32_t*>(memory.physical_membase());
  // Out-of-buffer dwords read as 0, as in the interpreter.
  auto read = [&](uint32_t dword) {
    return dword >= fetch.address && dword < fetch.address + fetch.size
               ? xenos::GpuSwap(membase[dword], fetch.endian)
               : 0u;
  };
  for (uint32_t v = 0; v < count; ++v) {
    const uint32_t src = 16 * vertex_at(v) + fetch.address;
    for (uint32_t g = 0; g < 2; ++g) {
      for (uint32_t e = 0; e < 4; ++e) {
        const uint32_t index = start[g] + v * step[g] + e;
        if (index >= index_count) continue;
        const uint32_t d0 = read(src + 8 * g + 2 * e), d1 = read(src + 8 * g + 2 * e + 1);
        // .yxwz of (x, y, z, w) = (d0 lo, d0 hi, d1 lo, d1 hi).
        uint32_t c[4] = {d0 >> 16, d0 & 0xFFFF, d1 >> 16, d1 & 0xFFFF};
        if (swap_rb) std::swap(c[0], c[2]);
        uint32_t packed[4] = {c[0] | (c[1] << 16), c[2] | (c[3] << 16), 0, 0};
        xenos::Endian128 e32 = endian;  // as Sink::Flush
        if (endian == xenos::Endian128::k8in64) {
          std::swap(packed[0], packed[1]);
          e32 = xenos::Endian128::k8in32;
        } else if (endian == xenos::Endian128::k8in128) {
          std::swap(packed[0], packed[3]);
          std::swap(packed[1], packed[2]);
          e32 = xenos::Endian128::k8in32;
        }
        emit((base + (index << 3)) & 0x1FFFFFFF, Swap32(packed[0], e32), Swap32(packed[1], e32));
      }
    }
  }
  return true;
}

bool VerifyCopies() {
  static const bool verify = [] {
    const char* env = std::getenv("MANTRA_MEMEXPORT_VERIFY");
    return env && *env && *env != '0';
  }();
  return verify;
}

}  // namespace

bool RunMemExportDraw(const rex::graphics::RegisterFile& regs, rex::memory::Memory& memory,
                      const rex::graphics::Shader& vs, uint32_t index_count,
                      const MemExportIndices* index_buffer,
                      MemExportStats& stats, MemExportWritten written, void* context,
                      WorkerPool* pool) {
  if (!ShaderInterpreter::CanInterpretShader(vs)) {
    ++stats.unsupported;
    return false;
  }
  const uint32_t index_offset = regs[rex::graphics::XE_GPU_REG_VGT_INDX_OFFSET];
  const uint32_t min_index = regs[rex::graphics::XE_GPU_REG_VGT_MIN_VTX_INDX];
  const uint32_t max_index = regs[rex::graphics::XE_GPU_REG_VGT_MAX_VTX_INDX];
  const uint8_t* indices = nullptr;
  if (index_buffer) {
    indices = memory.TranslatePhysical<const uint8_t*>(index_buffer->guest_base);
    index_count = std::min<uint32_t>(index_count, index_buffer->count);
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

  const bool verify = VerifyCopies();
  std::unordered_map<uint32_t, uint64_t> expected;  // verify: address -> what CopyDraw wrote
  uint32_t lo = UINT32_MAX, hi = 0;
  const bool copied = CopyDraw(
      regs, memory, vs, index_count, vertex_at, [&](uint32_t address, uint32_t d0, uint32_t d1) {
        if (verify) {
          expected[address] = d0 | (uint64_t(d1) << 32);
          return;
        }
        auto* dest = memory.TranslatePhysical<uint32_t*>(address);
        if (!dest) return;
        dest[0] = d0;
        dest[1] = d1;
        lo = std::min(lo, address);
        hi = std::max(hi, address + 8);
        ++stats.elements;
        stats.bytes += 8;
      });
  if (copied && !verify) {
    if (hi > lo) written(context, lo, hi - lo);
    stats.vertices += index_count;
    ++stats.draws;
    return true;
  }

  // Vertices [begin, end) with an interpreter of their own.
  auto run = [&](uint32_t begin, uint32_t end, MemExportStats& out, MemExportWritten out_written,
                 void* out_context) {
    ShaderInterpreter interpreter(regs, memory);
    interpreter.SetShader(vs);
    Sink sink(memory, out, out_written, out_context);
    interpreter.SetExportSink(&sink);
    for (uint32_t i = begin; i < end; ++i) {
      float* r = interpreter.temp_registers();
      r[0] = float(vertex_at(i));
      r[1] = r[2] = r[3] = 0.0f;
      interpreter.Execute();
      sink.Flush();
      ++out.vertices;
    }
    if (sink.bad_format) ++out.unsupported;
  };

  // Big draws (the game's texture pool moves, hundreds of thousands of
  // vertices around a scene change, 100+ ms on one thread) are split over
  // the pool. Vertices are independent, as on the GPU, which runs them in
  // parallel too. Each chunk reports the one range it wrote.
  constexpr uint32_t kChunk = 512;
  if (pool && pool->helpers() && index_count >= 4 * kChunk) {
    struct Range {
      uint32_t lo = UINT32_MAX, hi = 0;
    };
    const size_t chunks = (index_count + kChunk - 1) / kChunk;
    std::mutex merge;
    bool any_bad = false;
    pool->Run(chunks, [&](size_t c) {
      MemExportStats local;
      Range range;
      const uint32_t begin = uint32_t(c) * kChunk;
      run(begin, std::min(index_count, begin + kChunk), local,
          [](void* ctx, uint32_t start, uint32_t length) {
            auto* r = static_cast<Range*>(ctx);
            r->lo = std::min(r->lo, start);
            r->hi = std::max(r->hi, start + length);
          },
          &range);
      std::lock_guard<std::mutex> lock(merge);
      stats.vertices += local.vertices;
      stats.elements += local.elements;
      stats.bytes += local.bytes;
      any_bad |= local.unsupported != 0;
      if (range.hi > range.lo) written(context, range.lo, range.hi - range.lo);
    });
    if (any_bad) ++stats.unsupported;  // once per draw, as on one thread
  } else {
    run(0, index_count, stats, written, context);
  }
  ++stats.draws;
  if (copied) {  // verify: what the interpreter wrote vs CopyDraw
    static uint64_t checked = 0, mismatched = 0;
    for (const auto& [address, value] : expected) {
      const auto* dest = memory.TranslatePhysical<const uint32_t*>(address);
      if (!dest) continue;
      const uint64_t actual = dest[0] | (uint64_t(dest[1]) << 32);
      ++checked;
      if (actual != value && ++mismatched <= 20) {
        MANTRA_WARN("memexport verify: {:08X} copy {:016X} interpreter {:016X}", address, value,
                    actual);
      }
    }
    if ((stats.draws & 1023) == 0) {
      MANTRA_INFO("memexport verify: {} elements checked, {} differ", checked, mismatched);
    }
  } else if (verify && vs.ucode_data_hash() == kCopyShaderHash) {
    MANTRA_WARN_ONCE("memexport verify: the copy shader ran without the copy path (constants)");
  }
  return true;
}

}  // namespace mantra
