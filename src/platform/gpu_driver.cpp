#include "gpu_driver.h"

#if defined(ASURA_ADRENOTOOLS)
#include <android/api-level.h>
#include <dlfcn.h>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

#include <adrenotools/driver.h>
#include <rex/logging.h>
#include <rex/ui/vulkan/instance.h>
#endif

namespace asura::platform {

#if defined(ASURA_ADRENOTOOLS)
namespace {

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path);
  return std::string((std::istreambuf_iterator<char>(in)), {});
}

// meta.json's "libraryName" (the driver .so in the same folder).
std::string LibraryName(const std::string& text) {
  const size_t key = text.find("\"libraryName\"");
  if (key == std::string::npos) return {};
  const size_t open = text.find('"', text.find(':', key) + 1);
  if (open == std::string::npos) return {};
  const size_t close = text.find('"', open + 1);
  if (close == std::string::npos) return {};
  return text.substr(open + 1, close - open - 1);
}

// meta.json's "minApi" (the oldest Android API level it's built for), 0 if none.
int MinApi(const std::string& text) {
  const size_t key = text.find("\"minApi\"");
  if (key == std::string::npos) return 0;
  const size_t colon = text.find(':', key);
  if (colon == std::string::npos) return 0;
  return std::atoi(text.c_str() + colon + 1);
}

bool ContainsNoCase(std::string text, std::string_view word) {
  for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  return text.find(word) != std::string::npos;
}

// Whether the file contains `word` (read in 1 MB chunks).
bool FileContains(const std::filesystem::path& path, std::string_view word) {
  std::ifstream in(path, std::ios::binary);
  std::string buffer;
  std::vector<char> chunk(size_t(1) << 20);
  while (in.read(chunk.data(), std::streamsize(chunk.size())), in.gcount() > 0) {
    buffer.append(chunk.data(), size_t(in.gcount()));
    if (buffer.find(word) != std::string::npos) return true;
    buffer.erase(0, buffer.size() - (word.size() - 1));  // keep a word split across chunks
  }
  return false;
}

// By name, else by the library's contents: some Turnip builds are named after
// the app they came from (Rutabaga, GameHub) or ship as vulkan.adreno.so.
bool IsTurnip(const std::string& name, const std::string& library,
              const std::filesystem::path& library_path) {
  return ContainsNoCase(library, "freedreno") || ContainsNoCase(name, "turnip") ||
         ContainsNoCase(library, "turnip") || FileContains(library_path, "TU_DEBUG");
}

// Custom Turnip builds (forks of Mesa main) showed purple tints, scan lines,
// coloured blocks and exploding vertices that players can't easily narrow
// down. Their usual suspects are turned off before the driver starts, each
// unless set already (env.txt, Settings > Advanced; an empty value keeps the
// driver's default):
//   TU_DEBUG=noubwc           no UBWC compression on any image, also on builds
//                             without VK_EXT_image_compression_control
//                             (some GPU bandwidth)
//   IR3_SHADER_DEBUG=nofp16   no 16-bit lowering in the shader compiler
// (The renderer also decodes scaled vertex formats on the CPU on Turnip.)
void SetTurnipDefaults() {
  for (const auto& [variable, value] :
       {std::pair{"TU_DEBUG", "noubwc"}, std::pair{"IR3_SHADER_DEBUG", "nofp16"}}) {
    if (const char* set = std::getenv(variable)) {
      REXLOG_INFO("Turnip: {} left as set ({})", variable, *set ? set : "empty");
      continue;
    }
    setenv(variable, value, 1);
    REXLOG_INFO("Turnip: {}={}", variable, value);
  }
}

}  // namespace

bool LoadCustomGpuDriver(const std::string& name) {
  namespace fs = std::filesystem;
  if (name.empty()) return false;
  const char* drivers = std::getenv("ASURA_GPU_DRIVERS");
  const char* hooks = std::getenv("ASURA_NATIVE_LIB_DIR");
  if (!drivers || !*drivers || !hooks || !*hooks) {
    REXLOG_WARN("GPU driver {}: the app didn't say where drivers are; using the system's", name);
    return false;
  }
  const fs::path dir = fs::path(drivers) / name;
  const std::string meta = ReadText(dir / "meta.json");
  const std::string library = LibraryName(meta);
  std::error_code ec;
  if (library.empty() || !fs::is_regular_file(dir / library, ec)) {
    REXLOG_WARN("GPU driver {}: no meta.json or driver library in {}; using the system's", name,
                dir.string());
    return false;
  }
  // Built for a newer Android: it may load and then draw nothing (a PanVK
  // build with minApi 31 showed only black on Android 11).
  if (const int min_api = MinApi(meta), api = android_get_device_api_level(); min_api > api) {
    REXLOG_WARN("GPU driver {}: needs Android API {} (this phone: {}); using the system's",
                name, min_api, api);
    return false;
  }
  // The driver's own files (its shader cache) go here instead of /data/local.
  const fs::path redirect = fs::path(drivers) / "file_redirect";
  fs::create_directories(redirect, ec);
  const std::string driver_dir = dir.string() + "/";      // adrenotools appends the name
  const std::string redirect_dir = redirect.string() + "/";
  void* loader = adrenotools_open_libvulkan(
      RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM | ADRENOTOOLS_DRIVER_FILE_REDIRECT, nullptr, hooks,
      driver_dir.c_str(), library.c_str(), redirect_dir.c_str(), nullptr);
  if (!loader) {
    REXLOG_WARN("GPU driver {} ({}): adrenotools couldn't load it; using the system's", name,
                library);
    return false;
  }
  auto get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(dlsym(loader, "vkDestroyInstance"));
  if (!get_proc || !destroy) {
    REXLOG_WARN("GPU driver {}: the hooked loader has no entry points; using the system's", name);
    return false;
  }
  rex::ui::vulkan::VulkanInstance::SetLoaderOverride(get_proc, destroy);
  REXLOG_INFO("GPU driver: {} ({})", name, library);
  if (IsTurnip(name, library, dir / library)) SetTurnipDefaults();
  return true;
}
#else
bool LoadCustomGpuDriver(const std::string&) { return false; }
#endif

}  // namespace asura::platform
