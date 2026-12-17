#include "fault_report.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <rex/exception_handler.h>
#include <rex/logging.h>
#include <rex/logging/api.h>
#include <rex/runtime.h>
#include <rex/system/thread_state.h>
#include <rex/system/xfile.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <SDL3/SDL_messagebox.h>

#include "platform/platform.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#endif

namespace asura::debug {
namespace {

using rex::X_STATUS;  // for X_STATUS_SUCCESS

rex::Runtime* g_runtime = nullptr;
// mantra_log_fault_context (rexgpu-mantra), looked up at install: the GPU
// thread's step and breadcrumbs when a fault hits it (often a driver DLL).
int (*g_gpu_fault_context)() = nullptr;
std::atomic<uint64_t> g_last_pc{0};
std::atomic<uint64_t> g_last_address{0};
std::atomic<int> g_repeats{0};
std::atomic<int> g_reported{0};

constexpr int kMaxReports = 8;     // distinct faults described in full
constexpr int kStopAfter = 500;    // the same fault this many times in a row = stuck

// "libasura_wrath.so+0x1234 (symbol+0x10)", or the bare address.
std::string Where(uint64_t pc) {
#if !defined(_WIN32)
  Dl_info info{};
  if (dladdr(reinterpret_cast<void*>(pc), &info) && info.dli_fname) {
    std::string name = info.dli_fname;
    if (const auto slash = name.find_last_of('/'); slash != std::string::npos) {
      name = name.substr(slash + 1);
    }
    std::string text = fmt::format("{}+0x{:X}", name,
                                   pc - reinterpret_cast<uint64_t>(info.dli_fbase));
    if (info.dli_sname) {
      text += fmt::format(" ({}+0x{:X})", info.dli_sname,
                          pc - reinterpret_cast<uint64_t>(info.dli_saddr));
    }
    return text;
  }
#else
  // "amdvlk64.dll+0x1234": which DLL faulted (a driver's, the game's, Windows').
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(pc), &module) &&
      module) {
    char path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(module, path, MAX_PATH);
    std::string name(path, length);
    if (const auto slash = name.find_last_of("\\/"); slash != std::string::npos) {
      name = name.substr(slash + 1);
    }
    if (!name.empty()) {
      return fmt::format("{}+0x{:X}", name, pc - reinterpret_cast<uint64_t>(module));
    }
  }
#endif
  return fmt::format("0x{:X}", pc);
}

// Return addresses from the frame-pointer chain, staying inside this host
// thread's stack so a broken chain can't fault again.
void LogCallers(const rex::arch::Exception& ex) {
#if !defined(_WIN32)
  pthread_attr_t attr;
  if (pthread_getattr_np(pthread_self(), &attr) != 0) return;
  void* stack = nullptr;
  size_t size = 0;
  pthread_attr_getstack(&attr, &stack, &size);
  pthread_attr_destroy(&attr);
  const uint64_t low = reinterpret_cast<uint64_t>(stack);
  const uint64_t high = low + size;
#if REX_ARCH_ARM64
  uint64_t fp = ex.thread_context()->x[29];
  REXLOG_ERROR("  lr {}", Where(ex.thread_context()->x[30]));
#else
  uint64_t fp = ex.thread_context()->rbp;
#endif
  for (int i = 0; i < 12; ++i) {
    if (fp < low || fp + 16 > high || (fp & 7)) break;
    const uint64_t* frame = reinterpret_cast<const uint64_t*>(fp);
    const uint64_t next = frame[0];
    const uint64_t ret = frame[1];
    if (!ret) break;
    REXLOG_ERROR("  #{} {}", i, Where(ret));
    if (next <= fp) break;
    fp = next;
  }
#else
  (void)ex;
#endif
}

// The last guest file reads (XFile read observer), so a fault in code that
// works on loaded data (the game's LZX decompressor, say) names the file and
// the place it came from. A ring written by every reading thread; a slot torn
// by a concurrent write only garbles that line of a diagnostic.
struct FileRead {
  std::atomic<uint64_t> seq{0};  // 0 = empty, else the read's number + 1
  uint64_t time_ms = 0;
  uint64_t offset = 0;
  uint64_t file_size = 0;
  uint32_t thread = 0;  // guest thread handle, 0 = not a guest thread
  uint32_t buffer = 0;
  uint32_t length = 0;
  uint32_t got = 0;
  uint32_t status = 0;
  char path[112] = {};  // the end of the path when it doesn't fit
};
constexpr uint64_t kFileReads = 32;
FileRead g_file_reads[kFileReads];
std::atomic<uint64_t> g_file_read_count{0};
std::atomic<int> g_short_reads{0};
constexpr int kShortReadWarnings = 20;

uint32_t CurrentGuestThread() {
  rex::system::XThread* thread = rex::system::XThread::GetCurrentThread();
  return thread ? thread->handle() : 0;
}

void OnFileRead(const rex::system::XFile& file, uint32_t buffer, uint32_t length,
                uint64_t offset, size_t got, X_STATUS status) {
  const uint64_t n = g_file_read_count.fetch_add(1, std::memory_order_relaxed);
  FileRead& r = g_file_reads[n % kFileReads];
  r.seq.store(0, std::memory_order_relaxed);
  r.time_ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count());
  r.offset = offset;
  r.file_size = file.entry() ? file.entry()->size() : 0;
  r.thread = CurrentGuestThread();
  r.buffer = buffer;
  r.length = length;
  r.got = uint32_t(got);
  r.status = uint32_t(status);
  const std::string& path = file.path();
  const size_t keep = std::min(path.size(), sizeof(r.path) - 1);
  std::memcpy(r.path, path.data() + path.size() - keep, keep);
  r.path[keep] = 0;
  r.seq.store(n + 1, std::memory_order_release);

  // Fewer bytes than asked, before the end of the file: the game gets a
  // buffer with stale data in its tail. The host read now retries short
  // reads, so this should never show.
  if (status == X_STATUS_SUCCESS && got < length && offset + got < r.file_size &&
      g_short_reads.fetch_add(1, std::memory_order_relaxed) < kShortReadWarnings) {
    REXLOG_WARN("File read: {} bytes of {} at offset {} of {} ({} bytes), guest thread {:08X}",
                got, length, offset, path, r.file_size, r.thread);
  }
}

void LogFileReads() {
  const uint64_t count = g_file_read_count.load(std::memory_order_acquire);
  if (!count) return;
  const uint32_t thread = CurrentGuestThread();
  const uint64_t now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count());
  REXLOG_ERROR("  last file reads, oldest first (* = this thread):");
  const uint64_t first = count > kFileReads ? count - kFileReads : 0;
  for (uint64_t n = first; n < count; ++n) {
    const FileRead& r = g_file_reads[n % kFileReads];
    if (r.seq.load(std::memory_order_acquire) != n + 1) continue;  // overwritten or torn
    REXLOG_ERROR("  {} -{} ms thread {:08X} {} @{:X} len {:X} got {:X} status {:X} -> buf {:08X}-{:08X}",
                 thread && r.thread == thread ? '*' : ' ', now - r.time_ms, r.thread, r.path,
                 r.offset, r.length, r.got, r.status, r.buffer, r.buffer + r.length);
  }
}

void LogGuestThread(rex::memory::Memory* memory) {
  rex::system::XThread* thread = rex::system::XThread::GetCurrentThread();
  if (!thread) {
    REXLOG_ERROR("  not a guest thread");
    return;
  }
  REXLOG_ERROR("  guest thread {:08X} '{}'", thread->handle(), thread->name());
  if (rex::runtime::ThreadState* state = rex::runtime::ThreadState::Get()) {
    const PPCContext* ctx = state->context();
    REXLOG_ERROR("  guest r1 {:08X} lr {:08X} (may be stale)", ctx->r1.u32,
                 static_cast<uint32_t>(ctx->lr));
  }
  if (memory && thread->pcr_ptr()) {
    const auto* pcr = memory->TranslateVirtual<const rex::system::X_KPCR*>(thread->pcr_ptr());
    REXLOG_ERROR("  guest stack {:08X}-{:08X}", static_cast<uint32_t>(pcr->stack_end_ptr),
                 static_cast<uint32_t>(pcr->stack_base_ptr));
  }
}

bool OnFault(rex::arch::Exception* ex, void*) {
  if (ex->code() != rex::arch::Exception::Code::kAccessViolation) return false;
  const uint64_t pc = ex->pc();
  const uint64_t address = ex->fault_address();
  const bool same_pc = g_last_pc.exchange(pc) == pc;
  const bool same = g_last_address.exchange(address) == address && same_pc;
  const int repeats = same ? g_repeats.fetch_add(1) + 1 : (g_repeats.store(0), 0);
  if (repeats == 0 && g_reported.fetch_add(1) < kMaxReports) {
    rex::memory::Memory* memory = g_runtime ? g_runtime->memory() : nullptr;
    const uint8_t* base = memory ? memory->virtual_membase() : nullptr;
    const uint64_t offset = address - reinterpret_cast<uint64_t>(base);
    if (base && address >= reinterpret_cast<uint64_t>(base) && offset < 0x100000000ull) {
      REXLOG_ERROR("Unhandled fault: {} guest {:08X} at {}",
                   ex->access_violation_operation() ==
                           rex::arch::Exception::AccessViolationOperation::kWrite
                       ? "write to"
                       : "access to",
                   static_cast<uint32_t>(offset), Where(pc));
    } else {
      REXLOG_ERROR("Unhandled fault: host {:016X} at {}", address, Where(pc));
    }
    LogCallers(*ex);
    LogGuestThread(memory);
    LogFileReads();
    if (g_gpu_fault_context) g_gpu_fault_context();
    rex::FlushLogging();
  }
  if (repeats == kStopAfter) {
    REXLOG_ERROR("The fault repeats ({} times); stopping instead of hanging", kStopAfter);
    rex::FlushLogging();
    std::abort();
  }
  return false;  // as before: the SDK resumes, the access faults again
}

}  // namespace

void InstallFaultReport(rex::Runtime* runtime) {
  if (g_runtime) return;
  g_runtime = runtime;
  g_gpu_fault_context = reinterpret_cast<int (*)()>(
      platform::LoadedLibrarySymbol("rexgpu-mantra", "mantra_log_fault_context"));
  // After the SDK's own handler (installed with guest memory), so this only
  // sees faults it declined.
  rex::arch::ExceptionHandler::Install(&OnFault, nullptr);
  rex::system::XFile::SetReadObserver(&OnFileRead);
}

void InstallDeviceLostHandler() {
  using Handler = void (*)(const char*);
  using SetHandler = void (*)(Handler);
  auto set = reinterpret_cast<SetHandler>(
      platform::LoadedLibrarySymbol("rexgpu-mantra", "mantra_set_device_lost_handler"));
  if (!set) return;  // another renderer (or an older mantra)
  set([](const char* message) {
    // ASURA_DEVICE_LOST_STAY=1: keep the (frozen) game running, for debugging.
    static const bool stay = [] {
      const char* env = std::getenv("ASURA_DEVICE_LOST_STAY");
      return env && *env && *env != '0';
    }();
    REXLOG_ERROR("Stopping: the GPU device was lost{}", stay ? " (ASURA_DEVICE_LOST_STAY set: staying)" : "");
    rex::FlushLogging();
    if (stay) return;
    if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Asura's Wrath Recompiled", message,
                                  nullptr)) {
      REXLOG_ERROR("device lost: no message box ({})", SDL_GetError());
    }
    rex::FlushLogging();
    std::_Exit(3);
  });
}

}  // namespace asura::debug
