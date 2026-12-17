// Native Bink video decoding: the game's Bink 1 library decodes each video
// frame with recompiled PowerPC code (sub_82E4A110, in Bink's own BINK code
// section). This decodes the same packet with FFmpeg's Bink decoder instead
// and writes the planes into Bink's frame buffers, where the game expects
// them.
//
// sub_82E4A110(frame_buffers, map, map_stride, packet, r7, packet_end, sizes, flags)
// decodes one frame (alpha, Y, Cr, Cb) of `packet` into the frame buffers
// that FrameNum does not name (FrameNum's holds the frame now shown, and
// the previous one for motion), or FrameNum's when there is only one. The
// packet is the file's frame data as big-endian 32-bit words.
// frame_buffers is Bink's BINKFRAMEBUFFERS (big-endian):
//   +0 TotalFrames, +4 YABufferWidth, +8 YABufferHeight,
//   +12 cRcBBufferWidth, +16 cRcBBufferHeight, +20 FrameNum,
//   +24 Frames[2], 48 bytes each: Y, cR, cB, A planes of
//       {Allocate, Buffer, BufferPitch}.
// `flags` are the file's video flags (header +0x24): 0x100000 alpha,
// 0x20000 grayscale, 0x8000 an older format (before 'i'). `map` (or 0) is
// one byte per 16x16 block, `map_stride` bytes a row: the decoder sets the
// changed blocks' to 1, and only those are copied on afterwards. It returns
// the percentage of the frame that changed.
//
// The output is byte-identical to the game's decoder (checked with
// ASURA_BINK=compare on the title and menu movies); FFmpeg takes ~40% less
// time per frame (plain C, without FFmpeg's assembly).
//
// Debugging: ASURA_BINK=0 keeps the game's decoder, =1 forces FFmpeg's,
// =probe logs the calls' arguments, =compare runs both and logs how the
// planes differ and the time each took. Otherwise SetNativeBink decides
// (the launcher's native_video).
#include "bink_native.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
extern AVCodec ff_bink_decoder;
}

namespace asura::game {
namespace {

std::atomic<bool> g_native{true};

enum class Mode { kGame, kProbe, kNative, kCompare };

Mode CurrentMode() {
  static const int env = [] {
    const char* v = std::getenv("ASURA_BINK");
    if (!v || !*v) return -1;
    if (std::string_view(v) == "probe") return 1;
    if (std::string_view(v) == "compare") return 3;
    return *v == '0' ? 0 : 2;
  }();
  if (env == 0) return Mode::kGame;
  if (env == 1) return Mode::kProbe;
  if (env == 2) return Mode::kNative;
  if (env == 3) return Mode::kCompare;
  return g_native.load(std::memory_order_relaxed) ? Mode::kNative : Mode::kGame;
}

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

constexpr uint32_t kFlagAlpha = 0x100000, kFlagGray = 0x20000, kFlagOld = 0x8000;
constexpr uint32_t kFrameSet = 48;

struct Plane {
  uint32_t buffer, pitch;
};
Plane PlaneOf(const uint8_t* base, uint32_t buffers, uint32_t frame, uint32_t plane) {
  const uint32_t at = buffers + 24 + frame * kFrameSet + plane * 12;
  return {Load32(base, at + 4), Load32(base, at + 8)};
}

void CopyPlane(uint8_t* base, Plane dst, const uint8_t* src, int src_pitch, uint32_t width,
               uint32_t height) {
  if (!dst.buffer || !src || dst.pitch < width) return;
  for (uint32_t y = 0; y < height; ++y) {
    std::memcpy(base + dst.buffer + uint64_t(y) * dst.pitch, src + int64_t(y) * src_pitch, width);
  }
}

void FfmpegLog(void*, int level, const char* format, va_list args) {
  if (level > AV_LOG_WARNING) return;
  char text[512];
  std::vsnprintf(text, sizeof(text), format, args);
  REXLOG_WARN("Bink (FFmpeg): {}", text);
}

// One FFmpeg decoder per Bink frame-buffer set (one per open video).
struct Decoder {
  std::mutex mutex;
  AVCodecContext* codec = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  uint32_t width = 0, height = 0, flags = 0;
  bool failed = false;
  uint64_t frames = 0;
  // The previous frame's planes (Y, cR, cB), for the changed-block map.
  std::vector<uint8_t> last[3];

  ~Decoder() {
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&codec);
  }

  bool Open(uint32_t w, uint32_t h, uint32_t video_flags) {
    width = w, height = h, flags = video_flags;
    static std::once_flag log_once;
    std::call_once(log_once, [] { av_log_set_callback(FfmpegLog); });
    codec = avcodec_alloc_context3(&ff_bink_decoder);
    packet = av_packet_alloc();
    frame = av_frame_alloc();
    if (!codec || !packet || !frame) return false;
    codec->width = int(w);
    codec->height = int(h);
    codec->codec_tag = MKTAG('B', 'I', 'K', 'i');
    codec->thread_count = 1;
    codec->extradata = static_cast<uint8_t*>(av_mallocz(4 + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!codec->extradata) return false;
    codec->extradata_size = 4;
    codec->extradata[0] = uint8_t(video_flags);
    codec->extradata[1] = uint8_t(video_flags >> 8);
    codec->extradata[2] = uint8_t(video_flags >> 16);
    codec->extradata[3] = uint8_t(video_flags >> 24);
    return avcodec_open2(codec, &ff_bink_decoder, nullptr) == 0;
  }

  int error = 0;  // FFmpeg's, of the last failure
  bool Decode(const uint8_t* data, uint32_t size) {
    if ((error = av_new_packet(packet, int(size))) < 0) return false;
    // Xbox Bink keeps the packet as big-endian 32-bit words (swapped after
    // reading, for PowerPC loads); FFmpeg reads the file's little-endian ones.
    const uint32_t words = size / 4;
    for (uint32_t i = 0; i < words; ++i) {
      uint32_t v;
      std::memcpy(&v, data + i * 4, 4);
      v = __builtin_bswap32(v);
      std::memcpy(packet->data + i * 4, &v, 4);
    }
    std::memcpy(packet->data + words * 4, data + words * 4, size - words * 4);
    error = avcodec_send_packet(codec, packet);
    av_packet_unref(packet);
    if (error < 0) return false;
    error = avcodec_receive_frame(codec, frame);
    if (error < 0) return false;
    ++frames;
    return true;
  }
};

std::atomic<uint64_t> g_decode_ns{0};  // debug timing (ASURA_BINK=compare)
std::atomic<uint32_t> g_movie_frames{0};  // the movie decoding (HBINK Frames)
std::mutex g_decoders_mutex;
std::unordered_map<uint32_t, std::unique_ptr<Decoder>> g_decoders;


// Decodes natively; false leaves the frame to the game's decoder.
bool DecodeNative(uint8_t* base, uint32_t buffers, uint32_t packet, uint32_t end,
                  uint32_t flags, uint32_t map, uint32_t map_stride, uint32_t* percent,
                  bool compare = false) {
  if (flags & (kFlagGray | kFlagOld)) return false;
  if (end <= packet || end - packet > (16u << 20)) return false;
  const uint32_t w = Load32(base, buffers + 4), h = Load32(base, buffers + 8);
  const uint32_t cw = Load32(base, buffers + 12), ch = Load32(base, buffers + 16);
  // FrameNum is the buffer holding the frame now shown; the new one goes
  // into the other (when there is one), as the game's decoder does.
  const uint32_t shown = Load32(base, buffers + 20);
  if (!w || !h || w > 4096 || h > 4096 || shown > 1) return false;
  const uint32_t current = PlaneOf(base, buffers, shown ^ 1, 0).buffer ? shown ^ 1 : shown;

  Decoder* decoder;
  {
    std::lock_guard<std::mutex> lock(g_decoders_mutex);
    auto& slot = g_decoders[buffers];
    if (!slot || slot->width != w || slot->height != h || slot->flags != flags) {
      slot = std::make_unique<Decoder>();
      if (!slot->Open(w, h, flags)) {
        REXLOG_WARN("Bink: FFmpeg's decoder did not open ({}x{}, flags {:X}); the game decodes", w,
                    h, flags);
        slot->failed = true;
      } else {
        REXLOG_INFO("Bink: decoding natively ({}x{}, flags {:X})", w, h, flags);
      }
    }
    decoder = slot.get();
  }
  std::lock_guard<std::mutex> lock(decoder->mutex);
  if (decoder->failed) return false;
  const auto decode_start = std::chrono::steady_clock::now();
  const bool decoded = decoder->Decode(base + packet, end - packet);
  g_decode_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - decode_start)
                              .count());
  if (!decoded) {
    // The game's decoder takes over for this video (FFmpeg's copy of the
    // previous frame would no longer match).
    REXLOG_WARN("Bink: native decoding failed at frame {} (FFmpeg error {}, packet {} bytes: "
                "{:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X}); the game decodes this video",
                decoder->frames, decoder->error, end - packet, base[packet], base[packet + 1],
                base[packet + 2], base[packet + 3], base[packet + 4], base[packet + 5],
                base[packet + 6], base[packet + 7]);
    decoder->failed = true;
    return false;
  }
  const AVFrame* f = decoder->frame;
  if (compare) {
    // Debug: the game's decoder already wrote this frame; how far is ours?
    const char* names[3] = {"Y", "cR", "cB"};
    const uint8_t* src[3] = {f->data[0], f->data[2], f->data[1]};
    const int pitch[3] = {f->linesize[0], f->linesize[2], f->linesize[1]};
    for (uint32_t p = 0; p < 3; ++p) {
      const Plane dst = PlaneOf(base, buffers, current, p);
      const uint32_t pw = p ? cw : w, ph = p ? ch : h;
      uint64_t differ = 0, sum = 0;
      int max = 0;
      for (uint32_t y = 0; y < ph && dst.buffer; ++y) {
        for (uint32_t x = 0; x < pw; ++x) {
          const int a = base[dst.buffer + uint64_t(y) * dst.pitch + x], b = src[p][int64_t(y) * pitch[p] + x];
          const int d = a > b ? a - b : b - a;
          differ += d != 0;
          sum += a;
          max = std::max(max, d);
        }
      }
      if (decoder->frames <= 3 || decoder->frames % 90 == 0) {
        REXLOG_INFO("Bink compare: frame {} {} at {:08X}: {} of {} bytes differ (max {}), game mean {:.1f}",
                    decoder->frames, names[p], dst.buffer, differ, uint64_t(pw) * ph, max,
                    double(sum) / (double(pw) * ph));
      }
    }
    return true;
  }
  const uint32_t fw = std::min<uint32_t>(w, uint32_t(f->width));
  const uint32_t fh = std::min<uint32_t>(h, uint32_t(f->height));
  const uint32_t fcw = std::min<uint32_t>(cw, uint32_t((f->width + 1) / 2));
  const uint32_t fch = std::min<uint32_t>(ch, uint32_t((f->height + 1) / 2));
  // The changed-block map (one byte per 16x16 block, `map_stride` per row):
  // the game's decoder sets a block's byte to 1 when it changes, and what
  // follows copies only those on. Ours: the blocks that differ from the
  // previous frame (every block on the first).
  {
    const uint32_t bw = (fw + 15) / 16, bh = (fh + 15) / 16;
    const uint8_t* planes[3] = {f->data[0], f->data[2], f->data[1]};
    const int pitches[3] = {f->linesize[0], f->linesize[2], f->linesize[1]};
    const uint32_t pw[3] = {fw, fcw, fcw}, ph[3] = {fh, fch, fch};
    const bool first = decoder->last[0].size() != size_t(fw) * fh;
    uint32_t changed = 0;
    for (uint32_t by = 0; by < bh; ++by) {
      for (uint32_t bx = 0; bx < bw; ++bx) {
        bool differs = first;
        for (int p = 0; p < 3 && !differs; ++p) {
          const uint32_t size = p ? 8 : 16;  // chroma is half size
          const uint32_t x0 = bx * size, y0 = by * size;
          const uint32_t x1 = std::min(x0 + size, pw[p]), y1 = std::min(y0 + size, ph[p]);
          for (uint32_t y = y0; y < y1 && !differs; ++y) {
            differs = std::memcmp(planes[p] + int64_t(y) * pitches[p] + x0,
                                  decoder->last[p].data() + size_t(y) * pw[p] + x0, x1 - x0) != 0;
          }
        }
        if (differs) {
          ++changed;
          if (map && map_stride >= bw) base[map + by * map_stride + bx] = 1;
        }
      }
    }
    for (int p = 0; p < 3; ++p) {
      decoder->last[p].resize(size_t(pw[p]) * ph[p]);
      for (uint32_t y = 0; y < ph[p]; ++y) {
        std::memcpy(decoder->last[p].data() + size_t(y) * pw[p], planes[p] + int64_t(y) * pitches[p],
                    pw[p]);
      }
    }
    if (percent) *percent = bw && bh ? changed * 100 / (bw * bh) : 100;
  }
  CopyPlane(base, PlaneOf(base, buffers, current, 0), f->data[0], f->linesize[0], fw, fh);
  CopyPlane(base, PlaneOf(base, buffers, current, 1), f->data[2], f->linesize[2], fcw, fch);  // cR = V
  CopyPlane(base, PlaneOf(base, buffers, current, 2), f->data[1], f->linesize[1], fcw, fch);  // cB = U
  if ((flags & kFlagAlpha) && f->data[3]) {
    CopyPlane(base, PlaneOf(base, buffers, current, 3), f->data[3], f->linesize[3], fw, fh);
  }
  return true;
}

void Probe(const PPCContext& ctx, const uint8_t* base) {
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) >= 12) return;
  const uint32_t fb = ctx.r3.u32;
  REXLOG_INFO(
      "Bink probe: fb {:08X} r4 {:08X} r5 {:08X} packet {:08X} r7 {:08X} r8 {:08X} (size {}) "
      "r9 {:08X} flags {:08X} | total {} Y {}x{} C {}x{} cur {} | f0 Y {:08X}/{} cR {:08X}/{} "
      "cB {:08X}/{} | f1 Y {:08X}/{}",
      fb, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32,
      int64_t(ctx.r8.u32) + 4 - int64_t(ctx.r6.u32), ctx.r9.u32, ctx.r10.u32, Load32(base, fb),
      Load32(base, fb + 4), Load32(base, fb + 8), Load32(base, fb + 12), Load32(base, fb + 16),
      Load32(base, fb + 20), Load32(base, fb + 28), Load32(base, fb + 32), Load32(base, fb + 40),
      Load32(base, fb + 44), Load32(base, fb + 52), Load32(base, fb + 56), Load32(base, fb + 76),
      Load32(base, fb + 80));
}

}  // namespace

void SetNativeBink(bool on) { g_native = on; }

// --- Black bars encoded in the movie ----------------------------------------
//
// Letterboxed movies and eyecatches carry their black bars in the frames.
// They're measured here (on the luma plane just decoded) and passed to the
// renderer, which in widescreen zooms the movie until they're gone.

// Rows of black at the top and bottom of a luma plane; -1 for a dark frame.
int BlackRows(const uint8_t* base, Plane y, uint32_t w, uint32_t h) {
  constexpr uint8_t kBlack = 40;
  auto black = [&](uint32_t row) {
    const uint8_t* line = base + y.buffer + uint64_t(row) * y.pitch;
    for (uint32_t x = 0; x < w; x += 8) {
      if (line[x] > kBlack) return false;
    }
    return true;
  };
  // A dim frame (fading in or out) shows bars wider than they are.
  constexpr uint8_t kBright = 96;
  const uint8_t* middle = base + y.buffer + uint64_t(h / 2) * y.pitch;
  uint8_t brightest = 0;
  for (uint32_t x = 0; x < w; x += 8) brightest = std::max(brightest, middle[x]);
  if (brightest < kBright) return -1;
  uint32_t top = 0, bottom = 0;
  while (top < h / 2 && black(top)) ++top;
  if (top == h / 2) return -1;
  while (bottom < h / 2 && black(h - 1 - bottom)) ++bottom;
  // Symmetric: a dark sky or floor is not a bar.
  return int(std::min(top, bottom));
}

// The game's movies, measured beforehand (all 1280x720), by frame count:
// those letterboxed have 58 rows of black top and bottom (a 1280x604
// picture); none of the others has any. Known from the first frame, where
// measuring has to wait for a bright one (most start fading in from black).
constexpr uint32_t kLetterboxed[] = {95, 290, 450, 545, 660, 690, 1240, 2344, 4250};
constexpr uint32_t kPlain[] = {90,   91,   151,  598,  795,  860,  901,  1238, 2133,
                               2348, 3088, 3776, 4606, 5584, 7226, 9547, 9737, 9901};
constexpr uint32_t kLetterboxRows = 58;  // of 720

void MeasureBars(uint8_t* base, uint32_t buffers, uint32_t frame) {
  const uint32_t w = Load32(base, buffers + 4), h = Load32(base, buffers + 8);
  const Plane y = PlaneOf(base, buffers, frame, 0);
  if (!y.buffer || !w || !h || w > 4096 || h > 4096 || y.pitch < w) return;
  // Per movie, the least seen (a dark scene widens them for a moment).
  const uint32_t frames = g_movie_frames.load(std::memory_order_relaxed);
  static uint32_t movie = 0, movie_w = 0, movie_h = 0, movie_frames = 0;
  static int least = -1;
  static bool known = false;  // from the table
  if (buffers != movie || w != movie_w || h != movie_h || frames != movie_frames) {
    movie = buffers, movie_w = w, movie_h = h, movie_frames = frames;
    least = -1;
    if (w == 1280 && h == 720) {
      for (uint32_t n : kLetterboxed) least = n == frames ? int(kLetterboxRows) : least;
      for (uint32_t n : kPlain) least = n == frames ? 0 : least;
    }
    known = least >= 0;
  }
  // Another movie (a mod's): measured. A picture on black (a logo) is not
  // letterboxed: only bars up to 15% of the height count.
  // A picture on black (a logo: the UE3 and SpeedTree intros) is not
  // letterboxed: rows past 15% of the height count as none. Dark frames teach
  // nothing, but the movie is still reported (the renderer only places what
  // it knows is a movie's frame: unreported, a logo was stretched in
  // widescreen).
  int rows = known ? least : BlackRows(base, y, w, h);
  if (rows > int(h * 15 / 100)) rows = 0;
  if (rows >= 0) least = least < 0 ? rows : std::min(least, rows);
  // Small ones (an edge of a few rows) are left alone.
  const double bars = least >= int(h / 40) ? double(least) / double(h) : 0.0;

  using SetMovie = void (*)(int, int, double);
  static SetMovie set = nullptr;
  if (!set) {
#if defined(_WIN32)
    HMODULE module = GetModuleHandleA("rexgpu-mantra.dll");
    if (module) set = reinterpret_cast<SetMovie>(GetProcAddress(module, "mantra_set_movie"));
#else
    void* module = dlopen("librexgpu-mantra.so", RTLD_NOW | RTLD_NOLOAD);
    if (module) set = reinterpret_cast<SetMovie>(dlsym(module, "mantra_set_movie"));
#endif
    if (!set) return;
  }
  static double logged = -1.0;
  if (bars != logged) {
    logged = bars;
    REXLOG_INFO("Bink: {}x{} movie, black bars {:.1f}% of its height each", w, h, bars * 100.0);
  }
  set(int(w), int(h), bars);
}

}  // namespace asura::game

extern "C" void __imp__sub_82E4A110(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82E4A110) {
  using namespace asura::game;
  // The frame being decoded into (as DecodeNative picks it), for MeasureBars.
  const uint32_t buffers = ctx.r3.u32;
  const uint32_t shown = Load32(base, buffers + 20);
  const uint32_t target =
      shown <= 1 && PlaneOf(base, buffers, shown ^ 1, 0).buffer ? shown ^ 1 : (shown & 1);
  struct Measure {
    uint8_t* base;
    uint32_t buffers, frame;
    ~Measure() { MeasureBars(base, buffers, frame); }
  } measure{base, buffers, target};
  switch (CurrentMode()) {
    case Mode::kGame:
      return __imp__sub_82E4A110(ctx, base);
    case Mode::kProbe:
      Probe(ctx, base);
      return __imp__sub_82E4A110(ctx, base);
    case Mode::kCompare: {
      // The arguments, before the call clobbers their registers.
      const uint32_t buffers = ctx.r3.u32, packet = ctx.r6.u32, end = ctx.r8.u32,
                     flags = ctx.r10.u32, map = ctx.r4.u32, stride = ctx.r5.u32;
      static std::vector<uint8_t> before;
      if (map) before.assign(base + map, base + map + 16384);
      const auto t0 = std::chrono::steady_clock::now();
      __imp__sub_82E4A110(ctx, base);
      const auto t1 = std::chrono::steady_clock::now();
      const uint64_t result = ctx.r3.u64;
      static std::atomic<int> maps_logged{0};
      if (map && maps_logged.fetch_add(1) < 40) {
        int hist_before[4] = {}, hist_after[4] = {}, changed = 0, last = -1;
        for (int i = 0; i < 16384; ++i) {
          const uint8_t a = before[i], b = base[map + i];
          hist_before[std::min<int>(a, 3)]++;
          hist_after[std::min<int>(b, 3)]++;
          changed += a != b;
          if (b) last = i;
        }
        REXLOG_INFO("Bink map {:08X} stride {} result {}: before 0/1/2/3+ {}/{}/{}/{}, after {}/{}/{}/{}, "
                    "{} changed, last nonzero {}",
                    map, stride, int(result), hist_before[0], hist_before[1], hist_before[2],
                    hist_before[3], hist_after[0], hist_after[1], hist_after[2], hist_after[3],
                    changed, last);
      }
      DecodeNative(base, buffers, packet, end, flags, 0, 0, nullptr, true);
      const auto t2 = std::chrono::steady_clock::now();
      {
        static std::atomic<uint64_t> game_ns{0}, native_ns{0}, count{0};
        game_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        (void)t2;
        native_ns += g_decode_ns.exchange(0);
        if (++count % 300 == 0) {
          REXLOG_INFO("Bink timing: game decoder {:.2f} ms/frame, FFmpeg {:.2f} ms/frame (300 frames)",
                      game_ns.exchange(0) / 300e6, native_ns.exchange(0) / 300e6);
        }
      }
      ctx.r3.u64 = result;
      return;
    }
    case Mode::kNative:
      break;
  }
  uint32_t percent = 100;
  if (!DecodeNative(base, ctx.r3.u32, ctx.r6.u32, ctx.r8.u32, ctx.r10.u32, ctx.r4.u32, ctx.r5.u32,
                    &percent)) {
    return __imp__sub_82E4A110(ctx, base);
  }
  ctx.r3.u64 = percent;  // how much of the frame changed
}


// The movie about to decode a frame (BinkDoFrame's handle): its frame count,
// for MeasureBars.
extern "C" void __imp__sub_82E433C8(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82E433C8) {
  asura::game::g_movie_frames = asura::game::Load32(base, ctx.r3.u32 + 8);
  __imp__sub_82E433C8(ctx, base);
}
