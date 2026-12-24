#include "discord_presence.h"

#if !defined(__ANDROID__)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging.h>

#include "../game/game_state.h"
#include "../platform/platform.h"
#include "../platform/stop_thread.h"
#include "about_info.h"
#include "launcher_text.h"
#include "save_data.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#ifndef ASURA_DISCORD_CLIENT_ID
#define ASURA_DISCORD_CLIENT_ID ""
#endif

namespace asura::ui {
namespace {

// Discord's IPC: frames of {u32 opcode, u32 length} (little-endian) + JSON.
enum Op : uint32_t { kHandshake = 0, kFrame = 1, kClose = 2 };

// The byte stream to the Discord app: a named pipe on Windows, a Unix
// socket elsewhere. One implementation per system; MakeTransport picks it.
class Transport {
 public:
  virtual ~Transport() = default;
  // Connects to the first Discord found.
  virtual bool Open() = 0;
  virtual void Close() = 0;
  virtual bool Write(const char* data, size_t size) = 0;
  // Exactly `size` bytes (false: closed, or nothing within 2 s).
  virtual bool Read(char* data, size_t size) = 0;
};

#ifdef _WIN32
class PipeTransport final : public Transport {
 public:
  ~PipeTransport() override { Close(); }

  bool Open() override {
    Close();
    for (int i = 0; i < 10; ++i) {
      const std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
      pipe_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                          0, nullptr);
      if (pipe_ != INVALID_HANDLE_VALUE) return true;
    }
    pipe_ = INVALID_HANDLE_VALUE;
    return false;
  }

  void Close() override {
    if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
    pipe_ = INVALID_HANDLE_VALUE;
  }

  bool Write(const char* data, size_t size) override {
    DWORD written = 0;
    return pipe_ != INVALID_HANDLE_VALUE &&
           WriteFile(pipe_, data, DWORD(size), &written, nullptr) && written == size;
  }

  bool Read(char* data, size_t size) override {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (size) {
      DWORD available = 0;
      if (pipe_ == INVALID_HANDLE_VALUE ||
          !PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
        return false;
      }
      if (!available) {
        if (std::chrono::steady_clock::now() > until) return false;
        Sleep(10);
        continue;
      }
      DWORD read = 0;
      if (!ReadFile(pipe_, data, DWORD((std::min)(size, size_t(available))), &read, nullptr) ||
          !read) {
        return false;
      }
      data += read;
      size -= read;
    }
    return true;
  }

 private:
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
};
using SystemTransport = PipeTransport;
#else
class SocketTransport final : public Transport {
 public:
  ~SocketTransport() override { Close(); }

  bool Open() override {
    Close();
    // Where the Discord app (native, Flatpak, Snap) puts its socket.
    std::vector<std::string> dirs;
    for (const char* var : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"}) {
      if (const char* dir = std::getenv(var); dir && *dir) dirs.push_back(dir);
    }
    dirs.push_back("/tmp");
    for (const std::string& dir : dirs) {
      for (const char* sub : {"", "/app/com.discordapp.Discord", "/snap.discord",
                              "/.flatpak/dev.vencord.Vesktop/xdg-run"}) {
        for (int i = 0; i < 10; ++i) {
          const std::string path = dir + sub + "/discord-ipc-" + std::to_string(i);
          sockaddr_un addr{};
          addr.sun_family = AF_UNIX;
          if (path.size() >= sizeof(addr.sun_path)) continue;
          std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
          const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
          if (fd < 0) return false;
          if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            timeval timeout{2, 0};  // replies come at once; never hang on one
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            fd_ = fd;
            return true;
          }
          close(fd);
        }
      }
    }
    return false;
  }

  void Close() override {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
  }

  bool Write(const char* data, size_t size) override {
    while (size) {
      const ssize_t n = send(fd_, data, size, MSG_NOSIGNAL);
      if (n <= 0) return false;
      data += n;
      size -= size_t(n);
    }
    return true;
  }

  bool Read(char* data, size_t size) override {
    while (size) {
      const ssize_t n = recv(fd_, data, size, 0);
      if (n <= 0) return false;
      data += n;
      size -= size_t(n);
    }
    return true;
  }

 private:
  int fd_ = -1;
};
using SystemTransport = SocketTransport;
#endif

// Discord's IPC framing over the system's transport.
class Connection {
 public:
  bool Open() { return transport_->Open(); }
  void Close() { transport_->Close(); }

  bool Send(Op op, const std::string& json) {
    std::string frame(8, '\0');
    const uint32_t header[2] = {op, uint32_t(json.size())};
    for (int i = 0; i < 8; ++i) frame[i] = char(header[i / 4] >> (8 * (i % 4)));
    frame += json;
    return transport_->Write(frame.data(), frame.size());
  }

  // The next frame (false: closed, or nothing within 2 s).
  bool Receive(uint32_t* op, std::string* json) {
    char header[8];
    if (!transport_->Read(header, 8)) return false;
    auto byte = [&](int i) { return uint32_t(uint8_t(header[i])); };
    *op = byte(0) | byte(1) << 8 | byte(2) << 16 | byte(3) << 24;
    const uint32_t size = byte(4) | byte(5) << 8 | byte(6) << 16 | byte(7) << 24;
    if (size > (1u << 20)) return false;
    json->assign(size, '\0');
    return transport_->Read(json->data(), size);
  }

 private:
  std::unique_ptr<Transport> transport_ = std::make_unique<SystemTransport>();
};

// The downloadable episodes by stage (their maps are BC-S<stage>); "L1": Lost Episode 1.
const char* DlcEpisode(int stage) {
  switch (stage) {
    case 120: return "11.5";
    case 170: return "15.5";
    case 210: return "19";
    case 220: return "20";
    case 230: return "21";
    case 250: return "22";
    case 260: return "L1";
    case 270: return "L2";
    default: return nullptr;
  }
}

std::string Json(const std::string& text) {
  std::string out = "\"";
  for (const char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char escaped[8];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(static_cast<unsigned char>(c)));
          out += escaped;
        } else {
          out += c;
        }
    }
  }
  return out + "\"";
}

// Discord limits both lines to 128 bytes: cut at a UTF-8 character.
std::string Fit(std::string text) {
  if (text.size() <= 128) return text;
  size_t end = 125;
  while (end && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
  return text.substr(0, end) + "...";
}

std::string Format(const char* format, const std::string& value) {
  char text[256];
  std::snprintf(text, sizeof(text), format, value.c_str());
  return text;
}

struct Status {
  std::string details, state;
  bool operator==(const Status&) const = default;
};

Status Describe(const game::GameState& g, const std::filesystem::path& game_root,
                uint32_t language) {
  Status s;
  switch (g.place) {
    case game::Place::kStarting:
      s.details = T("Starting the game");
      break;
    case game::Place::kMainMenu:
      s.details = T("In the main menu");
      break;
    case game::Place::kEpisodeMenu:
      s.details = T("Choosing an episode");
      break;
    case game::Place::kExtras:
      s.details = T("Looking at the extras");
      break;
    case game::Place::kCredits:
      s.details = T("Watching the credits");
      break;
    case game::Place::kEpisode: {
      EpisodeInfo episode;
      if (FindEpisode(game_root, language, g.stage, &episode) && !episode.number.empty()) {
        std::string number = episode.number;  // "18_A" -> "18 A"
        for (char& c : number) c = c == '_' ? ' ' : c;
        s.details = Format(T("Episode %s"), number);
        if (!episode.title.empty()) s.details += ": " + episode.title;
      } else if (const char* dlc = DlcEpisode(g.stage)) {
        // Downloadable episodes: not in the game's own chapter list.
        // Their titles are in the game's own text (S120, ...).
        s.details = dlc[0] == 'L' ? Format(T("Lost Episode %s"), std::string(dlc + 1))
                                  : Format(T("Episode %s"), std::string(dlc));
        const std::string title = EpisodeTitle(game_root, language, g.stage);
        if (!title.empty()) s.details += ": " + title;
      } else {
        s.details = T("Playing an episode");
      }
      break;
    }
  }
  if (g.options) {
    s.state = T("In the options");
  } else if (g.paused) {
    s.state = T("Paused");
  }
  s.details = Fit(s.details);
  s.state = Fit(s.state);
  return s;
}

std::string ClientId() {
  if (const char* id = std::getenv("ASURA_DISCORD_CLIENT_ID")) return id;
  return ASURA_DISCORD_CLIENT_ID;
}

StopThread g_thread;

void Run(StopToken stop, std::string client_id, std::filesystem::path game_root, uint32_t language) {
  const int64_t started = int64_t(std::time(nullptr));
  Connection connection;
  bool connected = false;
  Status shown;
  bool any_shown = false;
  uint32_t nonce = 0;
  auto next_try = std::chrono::steady_clock::now();
  // Discord drops updates sent too close together (about one per 15 s), and a
  // dropped one stays lost: a change waits for its turn, and the latest wins.
  auto next_send = std::chrono::steady_clock::now();
  while (!stop.stop_requested()) {
    if (!connected && std::chrono::steady_clock::now() >= next_try) {
      // Discord may start after the game: try again every 15 s.
      next_try = std::chrono::steady_clock::now() + std::chrono::seconds(15);
      uint32_t op = 0;
      std::string reply;
      if (connection.Open() &&
          connection.Send(kHandshake, "{\"v\":1,\"client_id\":" + Json(client_id) + "}") &&
          connection.Receive(&op, &reply) && op == kFrame &&
          reply.find("\"READY\"") != std::string::npos) {
        connected = true;
        any_shown = false;
        next_send = std::chrono::steady_clock::now();
        REXLOG_INFO("Discord: connected");
      } else {
        if (op == kClose) REXLOG_WARN("Discord: refused the application id: {}", reply);
        connection.Close();
      }
    }
    if (connected) {
      const Status status = Describe(game::CurrentGameState(), game_root, language);
      if ((!any_shown || !(status == shown)) && std::chrono::steady_clock::now() >= next_send) {
        next_send = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        std::string activity = "{\"details\":" + Json(status.details);
        if (!status.state.empty()) activity += ",\"state\":" + Json(status.state);
        activity += ",\"timestamps\":{\"start\":" + std::to_string(started) + "}";
        activity += ",\"assets\":{\"large_image\":\"icon\",\"large_text\":" +
                    Json("Asura's Wrath Recompiled") + "}";
        // Shown to others looking at the status (not to the player).
        activity += ",\"buttons\":[{\"label\":\"GitHub\",\"url\":" + Json(kRepositoryUrl) + "}]}";
        const std::string command =
            "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(platform::ProcessId()) +
            ",\"activity\":" + activity + "},\"nonce\":\"" + std::to_string(++nonce) + "\"}";
        uint32_t op = 0;
        std::string reply;
        if (connection.Send(kFrame, command) && connection.Receive(&op, &reply) && op == kFrame) {
          if (reply.find("\"ERROR\"") != std::string::npos) {
            REXLOG_WARN("Discord: status refused: {}", reply);
          }
          shown = status;
          any_shown = true;
        } else {
          REXLOG_INFO("Discord: disconnected");
          connection.Close();
          connected = false;
        }
      }
    }
    for (int i = 0; i < 20 && !stop.stop_requested(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
  // Closing the connection clears the status.
}

}  // namespace

void StartDiscordPresence(const std::filesystem::path& game_root, uint32_t language) {
  const std::string client_id = ClientId();
  if (client_id.empty()) {
    REXLOG_INFO("Discord: no application id in this build: status off");
    return;
  }
  g_thread = StopThread([client_id, game_root, language](StopToken stop) {
    Run(stop, client_id, game_root, language);
  });
}

void StopDiscordPresence() { g_thread.Stop(); }

}  // namespace asura::ui

#else  // Android: no Discord app to talk to.

namespace asura::ui {
void StartDiscordPresence(const std::filesystem::path&, uint32_t) {}
void StopDiscordPresence() {}
}  // namespace asura::ui

#endif
