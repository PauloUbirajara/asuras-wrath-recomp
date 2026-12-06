// asura_wrath - ReXGlue Recompiled Project

#include "generated/default/asurawrath_init.h"

#include "asura_wrath_app.h"

#ifdef _WIN32
#include <exception>
#include <string>

namespace {
// An exception nobody catches (e.g. at start, before the log exists) ends the
// program with abort(): on Windows the window never shows and the only trace
// is "ucrtbase.dll, 0xc0000409" in the Event Viewer. Say what it was instead.
[[noreturn]] void ShowUncaught() {
  std::string what = "an unknown error";
  if (const auto current = std::current_exception()) {
    try {
      std::rethrow_exception(current);
    } catch (const std::exception& e) {
      what = e.what();
    } catch (...) {
    }
  }
  const std::string text = "Asura's Wrath Recompiled stopped: " + what +
                           "\n\nPlease include this message when reporting the issue.";
  std::wstring wide(text.size(), L'\0');
  wide.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), wide.data(),
                                         int(wide.size()))));
  MessageBoxW(nullptr, wide.c_str(), L"Asura's Wrath Recompiled", MB_OK | MB_ICONERROR);
  std::abort();
}
const auto g_previous_terminate = std::set_terminate(ShowUncaught);
}  // namespace
#endif

REX_DEFINE_APP(asura_wrath, AsuraWrathApp::Create)
