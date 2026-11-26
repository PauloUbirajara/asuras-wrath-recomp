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
void InstallFaultReport(rex::Runtime* runtime);

}  // namespace asura::debug
