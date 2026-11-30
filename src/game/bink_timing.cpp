// TEMPORARY measurement (not for release): ASURA_BINK_TIMING=1 logs, every
// 5 s, the time the game spends in its Bink library's functions (guest code
// at 0x82E3D400-0x82E51500), to see what decoding videos costs.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>

#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/ppc/context.h>

namespace {

struct Counter {
  const char* name;
  std::atomic<uint64_t> calls{0}, ns{0};
};

bool Enabled() {
  static const bool on = [] {
    const char* env = std::getenv("ASURA_BINK_TIMING");
    return env && *env == '1';
  }();
  return on;
}

Counter* All();
constexpr int kCount = 15;

void MaybeReport() {
  using clock = std::chrono::steady_clock;
  static std::mutex mutex;
  static clock::time_point last = clock::now();
  std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
  if (!lock) return;
  const auto now = clock::now();
  const double seconds = std::chrono::duration<double>(now - last).count();
  if (seconds < 5) return;
  last = now;
  for (int i = 0; i < kCount; ++i) {
    Counter& c = All()[i];
    const uint64_t calls = c.calls.exchange(0), ns = c.ns.exchange(0);
    if (!calls) continue;
    REXLOG_INFO("bink timing: {} {} calls/s, {:.2f} ms/call, {:.1f} ms/s", c.name,
                calls / seconds, ns / 1e6 / calls, ns / 1e6 / seconds);
  }
}

struct Scope {
  Counter& c;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  explicit Scope(Counter& counter) : c(counter) {}
  ~Scope() {
    c.ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::steady_clock::now() - start)
                         .count());
    ++c.calls;
    MaybeReport();
  }
};

}  // namespace

#define TIMED(addr, index)                                    \
  extern "C" void __imp__sub_##addr(PPCContext&, uint8_t*);   \
  extern "C" REX_FUNC(sub_##addr) {                           \
    if (!Enabled()) return __imp__sub_##addr(ctx, base);      \
    Scope scope(All()[index]);                                \
    __imp__sub_##addr(ctx, base);                             \
  }

TIMED(82E47E38, 0)
TIMED(82E41B40, 1)
TIMED(82E3F300, 2)
TIMED(82E3F3D8, 3)
TIMED(82E43900, 4)
TIMED(82E3FDB0, 5)
TIMED(82E3FC08, 6)
TIMED(82E3FA58, 7)
TIMED(82E3D520, 8)
TIMED(82E3FF78, 9)
TIMED(82E43AB8, 10)
TIMED(82E43DC8, 11)
TIMED(82E41148, 12)
TIMED(82E431F0, 13)
TIMED(82E4A6B0, 14)

namespace {
Counter* All() {
  static Counter counters[kCount] = {
      {"82E47E38 (big)"}, {"82E41B40 (big)"}, {"82E3F300"}, {"82E3F3D8"}, {"82E43900"},
      {"82E3FDB0"},       {"82E3FC08"},       {"82E3FA58"}, {"82E3D520"}, {"82E3FF78"},
      {"82E43AB8"},       {"82E43DC8"},       {"82E41148"}, {"82E431F0"}, {"82E4A6B0"}};
  return counters;
}
}  // namespace
