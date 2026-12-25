// The single-file Windows build (tools/package.sh --windows): this small
// program with the game's files appended (tools/winpack/make_sfx.py), as the
// AppImage is on Linux.
//
// On start it unpacks the files once per version into
// %LOCALAPPDATA%\asura_wrath_recomp\app\<version> (later starts reuse them),
// removes older versions' folders, and runs asura_wrath.exe from there with
// the same arguments. ASURA_APP_FILE tells the game the file it was started
// from, so launcher.cfg stays next to it (platform_win.cpp LauncherDir), as
// $APPIMAGE does.
//
// Layout of the appended data (little endian):
//   payload: "ASWRPAK1", key (16 ASCII chars), u32 count, then per file:
//            u16 path length, path (UTF-8, '/'), u64 offset (from the
//            payload's start), u64 stored size, u64 size, u8 method
//            (0 stored, 1 zlib); then the file data
//   trailer: u64 payload offset (in this file), u64 payload size, "ASWRSFX1"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG  // only for its zlib decoder
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"

namespace fs = std::filesystem;

namespace {

constexpr char kTrailerMagic[8] = {'A', 'S', 'W', 'R', 'S', 'F', 'X', '1'};
constexpr char kPayloadMagic[8] = {'A', 'S', 'W', 'R', 'P', 'A', 'K', '1'};
constexpr wchar_t kGameExe[] = L"asura_wrath.exe";
constexpr wchar_t kDoneMarker[] = L".complete";

int Fail(const std::wstring& message) {
  MessageBoxW(nullptr, message.c_str(), L"Asura's Wrath Recompiled", MB_OK | MB_ICONERROR);
  return 1;
}

std::wstring Widen(const std::string& text) {
  if (text.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
  std::wstring out(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n);
  return out;
}

fs::path SelfPath() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    if (n == 0) return {};
    if (n < buffer.size()) {
      buffer.resize(n);
      return fs::path(buffer);
    }
    buffer.resize(buffer.size() * 2);
  }
}

fs::path LocalAppData() {
  PWSTR path = nullptr;
  fs::path out;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) out = path;
  CoTaskMemFree(path);
  return out;
}

struct Entry {
  std::string path;
  uint64_t offset = 0, stored = 0, size = 0;
  uint8_t method = 0;
};

template <typename T>
bool Get(const std::vector<char>& data, size_t& at, T& out) {
  if (at + sizeof(T) > data.size()) return false;
  std::memcpy(&out, data.data() + at, sizeof(T));
  at += sizeof(T);
  return true;
}

// A small window while the first start unpacks (it takes a while, and
// nothing else shows until the game's window opens).
class SetupWindow {
 public:
  SetupWindow() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"AsuraWrathSetup";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32514))  /* IDC_WAIT */;
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.hbrBackground = HBRUSH(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    const int w = 440, h = 120;
    window_ = CreateWindowExW(0, wc.lpszClassName, L"Asura's Wrath Recompiled",
                              WS_CAPTION | WS_VISIBLE, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                              (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr,
                              wc.hInstance, nullptr);
    if (!window_) return;
    RECT r;
    GetClientRect(window_, &r);
    text_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER, 10, 18,
                            r.right - 20, r.bottom - 30, window_, nullptr, wc.hInstance, nullptr);
    SendMessageW(text_, WM_SETFONT, WPARAM(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    Update(0);
  }
  ~SetupWindow() {
    if (window_) DestroyWindow(window_);
  }
  void Update(int percent) {
    if (!window_ || percent == percent_) return;
    percent_ = percent;
    const std::wstring line = L"Setting up the game for its first start: " +
                              std::to_wstring(percent) + L"%\n\nIt starts by itself when done.";
    SetWindowTextW(text_, line.c_str());
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }

 private:
  HWND window_ = nullptr;
  HWND text_ = nullptr;
  int percent_ = -1;
};

// Unpacks every file into `dir`, calling `progress` (0-100) as it goes.
// Returns an error message, or "" on success.
std::wstring Extract(std::ifstream& file, uint64_t payload_at, const std::vector<Entry>& entries,
                     const fs::path& dir, const std::function<void(int)>& progress) {
  std::vector<char> stored, data;
  uint64_t total = 0, done = 0;
  for (const Entry& e : entries) total += e.size;
  for (const Entry& e : entries) {
    progress(total ? int(done * 100 / total) : 100);
    done += e.size;
    const fs::path out = dir / fs::path(Widen(e.path)).make_preferred();
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    stored.resize(size_t(e.stored));
    file.seekg(std::streamoff(payload_at + e.offset));
    if (!file.read(stored.data(), std::streamsize(stored.size()))) {
      return L"The file is incomplete (download it again): " + Widen(e.path);
    }
    const char* bytes = stored.data();
    if (e.method == 1) {
      data.resize(size_t(e.size));
      const int n = stbi_zlib_decode_buffer(data.data(), int(data.size()), stored.data(),
                                            int(stored.size()));
      if (n < 0 || uint64_t(n) != e.size) {
        return L"The file is damaged (download it again): " + Widen(e.path);
      }
      bytes = data.data();
    }
    std::ofstream o(out, std::ios::binary | std::ios::trunc);
    o.write(bytes, std::streamsize(e.size));
    if (!o) return L"Could not write " + out.wstring() + L" (is the disk full?)";
  }
  return {};
}

// The arguments after the program name, as they were given.
std::wstring ArgumentTail() {
  const wchar_t* line = GetCommandLineW();
  if (*line == L'"') {
    ++line;
    while (*line && *line != L'"') ++line;
    if (*line) ++line;
  } else {
    while (*line && *line != L' ' && *line != L'\t') ++line;
  }
  return line;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  const fs::path self = SelfPath();
  std::ifstream file(self, std::ios::binary);
  if (!file) return Fail(L"Cannot read " + self.wstring());
  file.seekg(0, std::ios::end);
  const uint64_t file_size = uint64_t(file.tellg());
  char trailer[24];
  if (file_size < sizeof(trailer)) return Fail(L"This program has no game files attached.");
  file.seekg(std::streamoff(file_size - sizeof(trailer)));
  file.read(trailer, sizeof(trailer));
  uint64_t payload_at = 0, payload_size = 0;
  std::memcpy(&payload_at, trailer, 8);
  std::memcpy(&payload_size, trailer + 8, 8);
  if (!file || std::memcmp(trailer + 16, kTrailerMagic, 8) != 0 ||
      payload_at + payload_size + sizeof(trailer) != file_size) {
    return Fail(L"This program has no game files attached, or the download is incomplete.");
  }

  // The index: everything up to the first file's data.
  std::vector<char> head(size_t(std::min<uint64_t>(payload_size, 1 << 20)));
  file.seekg(std::streamoff(payload_at));
  file.read(head.data(), std::streamsize(head.size()));
  size_t at = 8;
  uint32_t count = 0;
  if (std::memcmp(head.data(), kPayloadMagic, 8) != 0 || head.size() < 28) {
    return Fail(L"The attached game files are damaged (download it again).");
  }
  const std::string key(head.data() + 8, 16);
  at = 24;
  if (!Get(head, at, count)) return Fail(L"The attached game files are damaged.");
  std::vector<Entry> entries(count);
  for (Entry& e : entries) {
    uint16_t length = 0;
    if (!Get(head, at, length) || at + length > head.size()) {
      return Fail(L"The attached game files are damaged.");
    }
    e.path.assign(head.data() + at, length);
    at += length;
    if (!Get(head, at, e.offset) || !Get(head, at, e.stored) || !Get(head, at, e.size) ||
        !Get(head, at, e.method) || e.offset + e.stored > payload_size ||
        e.path.find("..") != std::string::npos) {
      return Fail(L"The attached game files are damaged.");
    }
  }

  const fs::path base = LocalAppData() / L"asura_wrath_recomp" / L"app";
  const fs::path dir = base / Widen(key);
  std::error_code ec;
  if (!fs::exists(dir / kDoneMarker, ec)) {
    // Into a folder of its own first: a second copy started at the same
    // time, or an interrupted unpack, never leaves a half-filled version.
    const fs::path work = base / (Widen(key) + L".tmp" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(work, ec);
    fs::create_directories(work, ec);
    if (ec) return Fail(L"Cannot create " + work.wstring());
    std::wstring error;
    {
      SetupWindow setup;
      error = Extract(file, payload_at, entries, work, [&setup](int p) { setup.Update(p); });
    }
    if (!error.empty()) {
      fs::remove_all(work, ec);
      return Fail(error);
    }
    std::ofstream(work / kDoneMarker) << key;
    if (!MoveFileExW(work.c_str(), dir.c_str(), 0)) {
      // Another copy finished first, or a damaged one is in the way.
      if (fs::exists(dir / kDoneMarker, ec)) {
        fs::remove_all(work, ec);
      } else {
        fs::remove_all(dir, ec);
        if (!MoveFileExW(work.c_str(), dir.c_str(), 0)) {
          fs::remove_all(work, ec);
          return Fail(L"Cannot set up " + dir.wstring());
        }
      }
    }
    // Older versions' folders (and leftover unpacks); one still running
    // stays until the next start.
    for (const auto& old : fs::directory_iterator(base, ec)) {
      if (old.path() != dir) fs::remove_all(old.path(), ec);
    }
  }
  file.close();

  const fs::path exe = dir / kGameExe;
  std::wstring line = L"\"" + exe.wstring() + L"\"" + ArgumentTail();
  SetEnvironmentVariableW(L"ASURA_APP_FILE", self.c_str());
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr,
                      nullptr, &si, &pi)) {
    return Fail(L"Cannot start " + exe.wstring());
  }
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return int(code);
}
