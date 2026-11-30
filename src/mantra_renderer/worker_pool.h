#pragma once

// A small fork-join pool: Run(count, fn) calls fn(0..count-1) on the pool's
// threads and the calling thread, and returns when all calls are done. Used
// for CPU-heavy loops on the render thread (texture untiling / BC decoding),
// so they finish sooner without changing when their results are ready.

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace mantra {

class WorkerPool {
 public:
  WorkerPool() = default;
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;
  ~WorkerPool() { Stop(); }

  // `threads` helpers besides the caller (0: Run is a plain loop).
  void Start(unsigned threads) {
    Stop();
    quit_ = false;
    for (unsigned i = 0; i < threads; ++i) threads_.emplace_back([this] { Work(); });
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      quit_ = true;
    }
    wake_.notify_all();
    for (std::thread& t : threads_) t.join();
    threads_.clear();
  }

  unsigned helpers() const { return unsigned(threads_.size()); }

  void Run(size_t count, const std::function<void(size_t)>& fn) {
    if (threads_.empty() || count < 2) {
      for (size_t i = 0; i < count; ++i) fn(i);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      fn_ = &fn;
      count_ = count;
      next_.store(0, std::memory_order_relaxed);
      ++generation_;
    }
    wake_.notify_all();
    Drain(fn, count);
    // Every item is claimed now; wait only for helpers still running one.
    // Helpers that have not woken yet are not waited for (at their lower
    // priority that can take milliseconds while the game's threads run):
    // clearing fn_ here keeps them from joining this Run late.
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [this] { return active_ == 0; });
    fn_ = nullptr;
  }

 private:
  void Drain(const std::function<void(size_t)>& fn, size_t count) {
    for (size_t i; (i = next_.fetch_add(1, std::memory_order_relaxed)) < count;) fn(i);
  }

  void Work() {
#if defined(__linux__)
    // Below normal priority: the game's own threads (audio above all) come
    // first; the render thread does its share of each Run anyway.
    setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 5);
#endif
    uint64_t seen = 0;
    for (;;) {
      const std::function<void(size_t)>* fn;
      size_t count;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [&] { return quit_ || generation_ != seen; });
        if (quit_) return;
        seen = generation_;
        fn = fn_;
        count = count_;
        if (!fn) continue;  // that Run already finished
        ++active_;
      }
      Drain(*fn, count);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (--active_ == 0) done_.notify_one();
      }
    }
  }

  std::vector<std::thread> threads_;
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  const std::function<void(size_t)>* fn_ = nullptr;
  size_t count_ = 0;
  std::atomic<size_t> next_{0};
  unsigned active_ = 0;  // helpers inside Drain
  uint64_t generation_ = 0;
  bool quit_ = false;
};

}  // namespace mantra
