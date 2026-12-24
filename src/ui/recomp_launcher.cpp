#include "recomp_launcher.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem/devices/disc_image_device.h>
#include <rex/filesystem/devices/disc_image_entry.h>
#include <rex/filesystem/entry.h>

#include "../mantra_renderer/shader_cache_format.h"
#include "../platform/platform.h"
#include "dlc.h"
#include "launcher.h"

REXCVAR_DEFINE_STRING(game, "", "Asura",
                      "The game: its extracted folder (with default.xex) or its disc image (.iso)");
REXCVAR_DEFINE_BOOL(prepare, false, "Asura",
                    "Set up and exit: extract a --game disc image and build the shader cache, "
                    "printing progress lines (RecompLauncher's setup step)");

namespace asura::ui {

// launcher.cpp.
std::filesystem::path ShadergenPath();
uint32_t ShaderCacheVersion();
bool DlcShadersMissing();

namespace {

namespace fs = std::filesystem;

bool IsImage(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) return false;
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return ext == ".iso" || ext == ".xiso";
}

fs::path GameArgument() {
  const std::string value = REXCVAR_GET(game);
  return value.empty() ? fs::path() : fs::path(value);
}

// Where --prepare extracts a disc image: in the cache (backups and
// RecompLauncher's cloud saves skip it), one copy.
fs::path ExtractedFolder() {
  const auto cache = platform::CacheDir();
  return cache.empty() ? cache : cache / "game_files";
}
// Written once an extraction is complete: which image it came from.
fs::path ExtractedStamp() { return ExtractedFolder() / ".extracted_from"; }

std::string ImageSignature(const fs::path& image) {
  std::error_code ec;
  const auto size = fs::file_size(image, ec);
  return image.filename().string() + "\n" + std::to_string(ec ? 0 : size) + "\n";
}

bool ExtractedFrom(const fs::path& image) {
  std::ifstream in(ExtractedStamp(), std::ios::binary);
  if (!in) return false;
  std::stringstream text;
  text << in.rdbuf();
  std::error_code ec;
  return text.str() == ImageSignature(image) &&
         fs::is_regular_file(ExtractedFolder() / "default.xex", ec);
}

bool IsGameFolder(const fs::path& dir) {
  std::error_code ec;
  return fs::is_regular_file(dir / "default.xex", ec) &&
         fs::is_directory(dir / "BCGame" / "CookedXbox360", ec);
}

void Progress(double fraction, const std::string& text) {
  std::printf("progress %.3f %s\n", std::clamp(fraction, 0.0, 1.0), text.c_str());
  std::fflush(stdout);
}

int WrongInput(const std::string& reason) {
  std::printf("wrong-input game %s\n", reason.c_str());
  std::fflush(stdout);
  return 2;
}

int Fail(const std::string& reason) {
  std::printf("%s\n", reason.c_str());
  std::fflush(stdout);
  return 1;
}

std::string Gigabytes(uint64_t bytes) {
  char text[32];
  std::snprintf(text, sizeof(text), "%.1f GB", double(bytes) / double(1ull << 30));
  return text;
}

// Extracts `image` into ExtractedFolder(); progress from 0 to `share`.
// Empty on success, else the reason.
std::string Extract(const fs::path& image, double share, bool* wrong_input) {
  rex::filesystem::DiscImageDevice device("\\Device\\PrepareDisc", image);
  if (!device.Initialize() || !device.root()) {
    *wrong_input = true;
    return "Not an Xbox 360 disc image: " + image.filename().string();
  }
  if (!device.ResolvePath("default.xex") ||
      !device.ResolvePath("BCGame\\CookedXbox360\\GlobalShaderCache-Xbox360.bin")) {
    *wrong_input = true;
    return "This disc image isn't Asura's Wrath: " + image.filename().string();
  }
  const fs::path out = ExtractedFolder();
  std::error_code ec;
  // A copy from another image, or one a cancelled run left: start over.
  fs::remove_all(out, ec);
  fs::create_directories(out, ec);
  if (ec) return "Cannot create " + out.string() + ": " + ec.message();
  const uint64_t total = device.total_file_size();
  const auto space = fs::space(out, ec);
  if (!ec && space.available < total) {
    return "Not enough free space for the game's files: " + Gigabytes(total) + " needed, " +
           Gigabytes(space.available) + " free";
  }
  uint64_t done = 0;
  double shown = -1;
  std::string error;
  std::function<bool(const rex::filesystem::Entry&, const fs::path&)> copy =
      [&](const rex::filesystem::Entry& dir, const fs::path& to) {
        for (const auto& child : dir.children()) {
          const fs::path dest = to / child->name();
          if (child->attributes() & rex::filesystem::kFileAttributeDirectory) {
            fs::create_directories(dest, ec);
            if (!copy(*child, dest)) return false;
            continue;
          }
          const auto& entry = static_cast<const rex::filesystem::DiscImageEntry&>(*child);
          const uint8_t* data = entry.mmap()->data() + entry.data_offset();
          std::ofstream file(dest, std::ios::binary | std::ios::trunc);
          constexpr size_t kChunk = 8u << 20;
          for (size_t offset = 0; file && offset < entry.data_size(); offset += kChunk) {
            const size_t n = std::min(kChunk, entry.data_size() - offset);
            file.write(reinterpret_cast<const char*>(data + offset), std::streamsize(n));
            done += n;
            const double fraction = total ? share * double(done) / double(total) : 0;
            if (fraction - shown >= 0.005) {
              shown = fraction;
              Progress(fraction, "Unpacking the disc image (" + Gigabytes(done) + " of " +
                                     Gigabytes(total) + ")");
            }
          }
          if (!file) {
            error = "Could not write " + dest.string() + " (is the disk full?)";
            return false;
          }
        }
        return true;
      };
  if (!copy(*device.root(), out)) return error;
  std::ofstream(ExtractedStamp(), std::ios::binary) << ImageSignature(image);
  return {};
}

// Builds or updates the shader cache from `game`; progress from `from` to 1.
// Empty on success, else the reason.
std::string BuildShaders(const fs::path& game, double from) {
  const fs::path tool = ShadergenPath();
  std::error_code ec;
  if (!fs::is_regular_file(tool, ec)) return "mantra_shadergen not found next to the game";
  const fs::path out = ShaderCachePath();
  fs::create_directories(out.parent_path(), ec);
  std::vector<std::string> args = {tool.string(), "--game", game.string(), "--out", out.string(),
                                   "--parent", std::to_string(platform::ProcessId())};
  // A cache of this version: only what it misses (downloadable content added since).
  if (ShaderCacheVersion() == mantra::shader_cache::kVersion) args.push_back("--update");
  if (const auto dlc = DlcFolder(platform::FilesDir()); fs::is_directory(dlc, ec)) {
    args.push_back("--dlc");
    args.push_back(dlc.string());
  }
  for (const auto& dir : ShaderDumpDirs()) {
    args.push_back("--dumps");
    args.push_back(dir.string());
  }
  platform::Process process;
  if (std::string error; !process.Start(tool, args, /*capture_output=*/true, &error)) {
    return "Could not start mantra_shadergen: " + error;
  }
  const double read_share = (1.0 - from) * 0.15;  // reading the packages, then translating
  std::string line, last;
  char buffer[4096];
  for (;;) {
    const long n = process.Read(buffer, sizeof(buffer));
    if (n <= 0) break;
    for (long i = 0; i < n; ++i) {
      const char c = buffer[i];
      if (c != '\n' && c != '\r') {
        line += c;
        continue;
      }
      if (line.empty()) continue;
      unsigned a = 0, b = 0;
      if (std::sscanf(line.c_str(), " read %u/%u packages", &a, &b) == 2 && b) {
        Progress(from + read_share * a / b,
                 "Building the shaders: reading the game (" + std::to_string(a) + " of " +
                     std::to_string(b) + ")");
      } else if (std::sscanf(line.c_str(), " translated %u/%u", &a, &b) == 2 && b) {
        Progress(from + read_share + (1.0 - from - read_share) * a / b,
                 "Building the shaders (" + std::to_string(a) + " of " + std::to_string(b) + ")");
      } else {
        std::printf("%s\n", line.c_str());  // its own messages, for the log
        std::fflush(stdout);
        last = line;
      }
      line.clear();
    }
  }
  const platform::ExitStatus status = process.Wait();
  if (status.Ok()) return {};
  return "The shader build stopped (code " + std::to_string(status.code) + ")" +
         (last.empty() ? std::string() : ": " + last);
}

}  // namespace

bool FromRecompLauncher() {
  const char* value = std::getenv("RECOMPLAUNCHER");
  return value && std::string(value) == "1";
}

fs::path GameArgumentFolder() {
  const fs::path game = GameArgument();
  if (game.empty()) return {};
  std::error_code ec;
  if (fs::is_directory(game, ec)) return IsGameFolder(game) ? game : fs::path();
  if (IsImage(game) && ExtractedFrom(game)) return ExtractedFolder();
  return {};
}

bool PrepareRequested() { return REXCVAR_GET(prepare); }

int RunPrepare() {
  const fs::path game = GameArgument();
  if (game.empty()) return WrongInput("No game was given (--game=<folder or .iso>)");
  if (platform::FilesDir().empty()) return Fail("No folder for the game's files (ASURA_DATA_DIR)");
  std::error_code ec;
  fs::path folder;
  bool extracted = false;
  double from = 0;
  if (fs::is_directory(game, ec)) {
    if (!fs::is_regular_file(game / "default.xex", ec)) {
      return WrongInput("This folder has no default.xex: " + game.string());
    }
    if (!IsGameFolder(game)) return WrongInput("This folder isn't Asura's Wrath: " + game.string());
    folder = game;
  } else if (fs::is_regular_file(game, ec)) {
    folder = ExtractedFolder();
    from = 0.4;
    if (!ExtractedFrom(game)) {
      Progress(0, "Unpacking the disc image");
      bool wrong_input = false;
      if (std::string error = Extract(game, from, &wrong_input); !error.empty()) {
        return wrong_input ? WrongInput(error) : Fail(error);
      }
      extracted = true;
    }
  } else {
    return WrongInput("Not found: " + game.string());
  }

  if (ShaderCacheVersion() == mantra::shader_cache::kVersion && !DlcShadersMissing()) {
    Progress(1, extracted ? "Ready" : "Already built");
    return 0;
  }
  Progress(from, "Building the shaders (about 10 minutes, once)");
  if (std::string error = BuildShaders(folder, from); !error.empty()) return Fail(error);
  Progress(1, "Ready");
  return 0;
}

}  // namespace asura::ui
