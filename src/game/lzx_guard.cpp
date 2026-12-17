// The game's LZX decompressor (statically linked, used by the async loading
// thread for compressed package chunks) reads each block's code lengths
// through a 20-symbol "pretree" (sub_82B89420). It builds that tree's decode
// table with sub_82B89AC8 and ignores the result: on corrupt input the build
// fails, the table keeps stale stack contents, and the first decoded symbol
// indexes far past the 20-byte length array. On the 360 that stray read
// probably lands in mapped memory and the decoder then fails cleanly; here it
// faulted past the thread's stack, 500 times, and the game died (Mali-G57
// report, second boss fight).
//
// When the pretree build fails, its table is zeroed (every lookup decodes
// symbol 0, in range) and the decoder's error byte is set. sub_82B89420 then
// stops after one symbol, stores the error and returns failure, as for any
// other corrupt block, so the game reports its own decompression error.
// The main and length trees go through the same builder, but their callers
// check its result, so they are left alone.

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/types.h>

namespace {

// The decoder context (r3 of both functions).
constexpr uint32_t kInputPointer = 11012;  // u32: next input byte
constexpr uint32_t kInputEnd = 11016;      // u32: end of the input
constexpr uint32_t kError = 11959;         // u8: the decoder's error flag

// The pretree: 20 symbols, an 8-bit direct table.
constexpr uint32_t kPretreeSymbols = 20;
constexpr uint32_t kPretreeBits = 8;

constexpr int kWarnings = 10;
std::atomic<int> g_failures{0};

uint32_t LoadBe32(const uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, 4);
  return rex::byte_swap(value);
}

}  // namespace

// make_decode_table(ctx, symbols, lengths, bits, table, extra): 1 when built.
extern "C" void __imp__sub_82B89AC8(PPCContext& ctx, uint8_t* base);
extern "C" REX_FUNC(sub_82B89AC8) {
  const uint32_t decoder = ctx.r3.u32;
  const uint32_t symbols = ctx.r4.u32;
  const uint32_t bits = ctx.r6.u32 & 0xFF;
  const uint32_t table = ctx.r7.u32;
  __imp__sub_82B89AC8(ctx, base);
  if (ctx.r3.u32 != 0 || symbols != kPretreeSymbols || bits != kPretreeBits) return;

  std::memset(base + table, 0, size_t(2) << bits);
  base[decoder + kError] = 1;
  if (g_failures.fetch_add(1, std::memory_order_relaxed) < kWarnings) {
    REXLOG_WARN("LZX: corrupt compressed data (bad code lengths), decoder {:08X}, input {:08X} "
                "of {:08X}; the block fails instead of faulting",
                decoder, LoadBe32(base, decoder + kInputPointer),
                LoadBe32(base, decoder + kInputEnd));
  }
}
