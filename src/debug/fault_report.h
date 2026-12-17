#pragma once

namespace rex {
class Runtime;
}

namespace asura::debug {

// Logs where a memory fault the SDK can't handle comes from: host code
// address (module + offset, which tools/symbolize_fault.sh turns into the
// recompiled guest function), a few callers, the guest thread and its stack.
// The SDK resumes such a fault, so it repeats forever and the game freezes;
// after it has repeated for a while the process is stopped instead, so the
// log reaches the report and the player sees a crash rather than a hang.
// It also watches guest file reads: it warns about short reads and lists
// the last ones (file, offset, guest buffer) with each fault.
void InstallFaultReport(rex::Runtime* runtime);

// mantra stops rendering at a VK_ERROR_DEVICE_LOST (after logging what the
// GPU was running); this tells the player in a message box and exits, so the
// game doesn't sit frozen with sound playing. Call once mantra is loaded.
void InstallDeviceLostHandler();

}  // namespace asura::debug
