// What the GPU thread is doing, for the app's fault reporter: when a driver
// DLL faults while mantra records or submits, mantra_log_fault_context
// (plugin_main.cpp) logs the step below and the current submission's
// breadcrumbs (NativeCommandProcessor::LogFaultContext).
#pragma once

namespace mantra {

// The step the current thread is in (a string literal), or null.
inline thread_local const char* g_gpu_step = nullptr;

// Marks a step for the scope's duration. A fault inside leaves it set (the
// destructor never runs), which is the point.
class GpuStep {
 public:
  explicit GpuStep(const char* step) : previous_(g_gpu_step) { g_gpu_step = step; }
  ~GpuStep() { g_gpu_step = previous_; }
  GpuStep(const GpuStep&) = delete;
  GpuStep& operator=(const GpuStep&) = delete;

 private:
  const char* previous_;
};

}  // namespace mantra
