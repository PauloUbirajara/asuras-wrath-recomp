#include "fault_report.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>

#include <rex/exception_handler.h>
#include <rex/logging.h>
#include <rex/logging/api.h>
#include <rex/runtime.h>
#include <rex/system/thread_state.h>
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
