#pragma once
// The log file, with runs of the same kind of debug message folded together.
//
// Detailed logs repeat a few messages tens of thousands of times (the SDK's
// "XMA: Write to unknown register", mantra's "resolved surface ..." and
// "texture ..."). Debug and trace messages are kept per kind (category,
// level, thread and the message's words up to its first number), and a kind
// is written as one line once kCompactBatch of them are in, kCompactAge after
// the first, before a warning or error (all that is held: a fault comes after
// what led to it) or at exit:
//   [time] [debug] [apu] [t4420] XMA: Write to unknown register x40 (+20 ms): (0601): 00000002 x20 | (0601): 00000003 x20
// The rest of each message ("tail") is listed once per distinct tail, in
// first-seen order, with its count. A kind seen once is written as it was.
// Info and above are written at once, except the same line repeated right
// after itself (a fault the game retries 500 times): the first copy at once,
// the rest counted and written as one line when another line comes, kCompactAge
// after the last copy or at exit:
//   [time] [error] [sys] [t4420] Unhandled guest access violation: ... (+499x)
// ASURA_FULL_LOG=1: every
// message on its own line (the SDK's file sink).
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <spdlog/sinks/sink.h>

namespace asura::debug {

constexpr int kCompactBatch = 40;
constexpr std::chrono::milliseconds kCompactAge{2000};

// A file sink (appending to `path`) using `pattern` (spdlog's) for each line.
std::shared_ptr<spdlog::sinks::sink> MakeCompactFileSink(const std::filesystem::path& path,
                                                         const std::string& pattern);

// The first errors the sink wrote (at most 16), for a message box when the
// start fails (AsuraWrathApp::SetupPresentation). Empty without the sink.
std::vector<std::string> FirstErrors();

}  // namespace asura::debug
