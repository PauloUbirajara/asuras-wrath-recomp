#pragma once
// Android: the game lets go of its window's surface before Android takes it
// away (the app going to the background: Home, Recents, another app), and
// takes the new one when it comes back.
//
// SDL only queues SDL_EVENT_WINDOW_MINIMIZED when the activity stops and then
// parks this app's UI thread (its event loop) until the activity resumes, so
// the SDK's own handling of that event (window_sdl.cpp: detach the presenter
// from the surface) ran only after the return, long after surfaceDestroyed:
// the swapchain stayed tied to a surface Android had destroyed, and the
// picture stayed black. Here the presenter is detached from the window while
// SDL sends SDL_EVENT_WILL_ENTER_BACKGROUND (an event watch runs on the
// thread that queues it: the UI thread, before it parks), and
// GameActivity's surface (GameSurface.surfaceDestroyed) waits for that before
// letting Android destroy it. SDL_EVENT_DID_ENTER_FOREGROUND, sent once the
// new surface exists, attaches the presenter again.
//
// SDL drops a queued pause when a resume follows before its thread got to it
// (and the other way round): a surface Android replaces quickly (the return
// from the home screen, which is portrait, to the landscape game) then comes
// with no event at all, and the presenter stayed on the old surface, which
// nothing shows (black, while the game draws on: traces are fine). So every
// CHECK_MS the UI thread compares SDL's current Android window with the one
// the presenter was given, and attaches again when it changed; and after each
// return it attaches again twice more (a swapchain the presenter failed to
// make is only retried at the next resize).
//
// Header-only: included by asura_wrath_app.h alone (it has the JNI export).

#ifdef __ANDROID__

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>

#include <jni.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <rex/logging.h>
#include <rex/ui/presenter.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

namespace asura::platform {

class AndroidSurfaceLifecycle {
 public:
  // `window` and `presenter` are read when the app goes to the background:
  // the presenter exists only once the game runs.
  AndroidSurfaceLifecycle(rex::ui::WindowedAppContext& context,
                          std::function<rex::ui::Window*()> window,
                          std::function<rex::ui::Presenter*()> presenter)
      : context_(context), window_(std::move(window)), presenter_(std::move(presenter)) {
    SDL_AddEventWatch(&AndroidSurfaceLifecycle::Watch, this);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      current_ = this;
    }
    timer_ = SDL_AddTimer(kCheckMs, &AndroidSurfaceLifecycle::Tick, this);
  }
  ~AndroidSurfaceLifecycle() {
    if (timer_) SDL_RemoveTimer(timer_);
    SDL_RemoveEventWatch(&AndroidSurfaceLifecycle::Watch, this);
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_ == this) current_ = nullptr;
    released_ = true;
    released_changed_.notify_all();
  }
  AndroidSurfaceLifecycle(const AndroidSurfaceLifecycle&) = delete;
  AndroidSurfaceLifecycle& operator=(const AndroidSurfaceLifecycle&) = delete;

  // GameSurface.surfaceDestroyed (Android's UI thread): until the game has
  // let go of the surface, at most `timeout_ms` (the UI thread may be busy
  // with a frame; it never waits on this one). At once without a game.
  static bool WaitReleased(int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!current_) return true;
    const bool released = released_changed_.wait_for(
        lock, std::chrono::milliseconds(timeout_ms), [] { return released_ || !current_; });
    if (!released) {
      REXLOG_WARN("Android: the surface is going away while the game still presents to it");
    }
    return released;
  }

 private:
  static constexpr Uint32 kCheckMs = 500;
  static constexpr int kRetriesAfterReturn = 2;

  // SDL's timer thread: the check runs on the UI thread.
  static Uint32 SDLCALL Tick(void* self, SDL_TimerID, Uint32 interval) {
    auto* lifecycle = static_cast<AndroidSurfaceLifecycle*>(self);
    // One at a time: none pile up while the UI thread is parked (background).
    if (lifecycle->check_pending_.exchange(true)) return interval;
    lifecycle->context_.CallInUIThreadDeferred([lifecycle] {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (current_ != lifecycle) return;
      }
      lifecycle->check_pending_ = false;
      lifecycle->Check();
    });
    return interval;
  }

  // SDL's ANativeWindow for the game's window (null while there is none).
  static void* CurrentNativeWindow() {
    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    void* native = nullptr;
    if (windows && count > 0) {
      native = SDL_GetPointerProperty(SDL_GetWindowProperties(windows[0]),
                                      SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    }
    SDL_free(windows);
    return native;
  }

  // Gives the presenter the window's current surface again.
  void Attach(rex::ui::Window* window, rex::ui::Presenter* presenter, const char* why) {
    void* native = CurrentNativeWindow();
    window->SetPresenter(nullptr);
    window->SetPresenter(presenter);
    attached_native_ = native;
    REXLOG_INFO("Android: presenting to the surface again ({}; window {}x{}, native window {})",
                why, window->GetActualPhysicalWidth(), window->GetActualPhysicalHeight(),
                native);
  }

  // UI thread, every kCheckMs.
  void Check() {
    if (detached_) return;  // in the background
    void* native = CurrentNativeWindow();
    if (!native) return;  // between surfaces: SDL resumes once there is one
    if (!attached_native_) {
      attached_native_ = native;  // the SDK's own attach at start
      return;
    }
    const bool changed = native != attached_native_;
    if (!changed && retries_ <= 0) return;
    rex::ui::Window* window = window_ ? window_() : nullptr;
    rex::ui::Presenter* presenter = presenter_ ? presenter_() : nullptr;
    if (!window || !presenter) return;
    if (changed) {
      Attach(window, presenter, "the surface was replaced without a pause");
    } else {
      --retries_;
      Attach(window, presenter, "settling after the return");
    }
  }

  static bool SDLCALL Watch(void* self, SDL_Event* e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
      static_cast<AndroidSurfaceLifecycle*>(self)->OnBackground();
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
      static_cast<AndroidSurfaceLifecycle*>(self)->OnForeground();
    }
    return true;
  }

  // Both from Android_OnPause / Android_OnResume, in SDL's event pump: this
  // app's UI thread.
  void OnBackground() {
    if (!context_.IsInUIThread()) {
      REXLOG_WARN("Android: the background event came on another thread; the surface stays attached");
      SetReleased(true);
      return;
    }
    rex::ui::Window* window = window_ ? window_() : nullptr;
    rex::ui::Presenter* presenter = presenter_ ? presenter_() : nullptr;
    if (window && presenter && !detached_) {
      // Stops the guest output thread's presents and destroys the swapchain
      // and VkSurfaceKHR (Presenter::SetWindowSurfaceFromUIThread).
      window->SetPresenter(nullptr);
      detached_ = presenter;
      retries_ = 0;
      REXLOG_INFO("Android: in the background, presentation stopped");
    }
    SetReleased(true);
  }

  void OnForeground() {
    SetReleased(false);
    if (!context_.IsInUIThread() || !detached_) return;
    // SDL resumes only once the new surface exists (SDLSurface.surfaceChanged):
    // SetPresenter makes the swapchain for it. The MINIMIZED / RESTORED pair
    // still queued redoes this once (window_sdl.cpp), harmlessly.
    rex::ui::Window* window = window_ ? window_() : nullptr;
    rex::ui::Presenter* presenter = detached_;
    detached_ = nullptr;
    if (window) {
      Attach(window, presenter, "back in the foreground");
      retries_ = kRetriesAfterReturn;
    }
  }

  static void SetReleased(bool released) {
    std::lock_guard<std::mutex> lock(mutex_);
    released_ = released;
    released_changed_.notify_all();
  }

  rex::ui::WindowedAppContext& context_;
  std::function<rex::ui::Window*()> window_;
  std::function<rex::ui::Presenter*()> presenter_;
  rex::ui::Presenter* detached_ = nullptr;  // UI thread only
  void* attached_native_ = nullptr;          // UI thread only: the ANativeWindow last given
  int retries_ = 0;                          // UI thread only
  SDL_TimerID timer_ = 0;
  std::atomic<bool> check_pending_{false};

  static inline std::mutex mutex_;
  static inline std::condition_variable released_changed_;
  static inline AndroidSurfaceLifecycle* current_ = nullptr;
  static inline bool released_ = false;
};

}  // namespace asura::platform

// GameActivity.GameSurface.surfaceDestroyed: true once the game has let go of
// the surface (or there is no game), false after `timeout_ms`.
extern "C" JNIEXPORT jboolean JNICALL
Java_org_asurawrath_recompiled_GameActivity_nativeWaitSurfaceReleased(JNIEnv*, jclass,
                                                                      jint timeout_ms) {
  return asura::platform::AndroidSurfaceLifecycle::WaitReleased(int(timeout_ms)) ? JNI_TRUE
                                                                                 : JNI_FALSE;
}

#endif  // __ANDROID__
