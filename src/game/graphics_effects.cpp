#include "graphics_effects.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <rex/logging.h>
#include <rex/runtime.h>

#include "../ui/game_assets.h"
#include "../ui/translation.h"
#include "game_files.h"

namespace asura::game {
namespace {

// The value a quality level gives a [SystemSettings] key, or "" to leave it.
// `value`: the game's (High). Levels above what a setting has don't occur.
std::string QualityValue(size_t setting, uint8_t level, std::string_view key,
                         std::string_view value) {
  const std::string_view name = kGraphicsQualities[setting].key;
  auto pick = [&](const char* low, const char* medium, const char* ultra = "") -> std::string {
    return level == kQualityLow ? low : level == kQualityMedium ? medium
                                      : level == kQualityUltra ? ultra : "";
  };
  if (name == "textures") {
    // Each texture group's LODBias raised: one mip level (half the size) per
    // step. The menus' and render targets' groups stay.
    if (key.rfind("TEXTUREGROUP_", 0) != 0 || key == "TEXTUREGROUP_UI" ||
        key == "TEXTUREGROUP_RenderTarget" || level >= kQualityHigh) {
      return {};
    }
    const size_t at = value.find("LODBias=");
    if (at == std::string_view::npos) return {};
    const size_t digits = at + 8;
    size_t end = digits;
    while (end < value.size() && value[end] >= '0' && value[end] <= '9') ++end;
    if (end == digits) return {};
    const int bias = std::stoi(std::string(value.substr(digits, end - digits)));
    const int raised = bias + (level == kQualityLow ? 2 : 1);
    return std::string(value.substr(0, digits)) + std::to_string(raised) +
           std::string(value.substr(end));
  }
  if (name == "filtering") {
    if (key == "MaxAnisotropy") return pick("1", "2", "16");
    return {};
  }
  if (name == "models") {
    if (key == "DetailMode") return pick("0", "1");
    if (key == "SkeletalMeshLODBias") return pick("2", "1");
    if (key == "ParticleLODBias") return pick("2", "1");
    return {};
  }
  if (name == "draw_distance") {
    if (key == "MaxDrawDistanceScale") return pick("0.5", "0.75", "2");
    return {};
  }
  if (name == "shadows") {
    if (level == kQualityOff) {
      const bool off = key == "DynamicShadows" || key == "LightEnvironmentShadows" ||
                       key == "bAllowWholeSceneDominantShadows";
      return off ? "False" : "";
    }
    if (key == "MaxShadowResolution") return pick("512", "768", "2048");
    if (key == "MaxWholeSceneDominantShadowResolution") return pick("640", "1024", "2048");
    if (key == "ShadowFilterQualityBias") return pick("-1", "", "1");
    return {};
  }
  return {};
}

// A stick axis binding's value with its DeadZone= set to `deadzone`, or ""
// when `value` binds no stick axis. The game binds the pad's axes both by
// their names (XboxTypeS_LeftX) and through its Game_* aliases.
std::string StickDeadZone(std::string_view value, const float (&deadzone)[2]) {
  static constexpr std::pair<const char*, int> kAxes[] = {
      {"Name=\"XboxTypeS_LeftX\"", 0},  {"Name=\"XboxTypeS_LeftY\"", 0},
      {"Name=\"Game_Movement\"", 0},    {"Name=\"Game_Turn\"", 0},
      {"Name=\"XboxTypeS_RightX\"", 1}, {"Name=\"XboxTypeS_RightY\"", 1},
      {"Name=\"Game_LookX\"", 1},       {"Name=\"Game_LookY\"", 1},
  };
  int stick = -1;
  for (const auto& [name, which] : kAxes) {
    if (value.find(name) != std::string_view::npos) stick = which;
  }
  if (stick < 0 || deadzone[stick] < 0) return {};
  const size_t at = value.find("DeadZone=");
  if (at == std::string_view::npos) return {};
  const size_t digits = at + 9;
  size_t end = digits;
  while (end < value.size() && (std::isdigit(uint8_t(value[end])) || value[end] == '.')) ++end;
  char number[16];
  std::snprintf(number, sizeof(number), "%.2f", double(std::min(deadzone[stick], 0.9f)));
  return std::string(value.substr(0, digits)) + number + std::string(value.substr(end));
}

// Coalesced_<LANG>.bin, big-endian: i32 file count, then per file an FString
// name, i32 section count, per section an FString name, i32 key count and
// FString key/value pairs. FString: i32 length counting the terminating zero,
// positive = ANSI bytes, negative = UTF-16LE units.
class Patcher {
 public:
  Patcher(const std::vector<uint8_t>& in, const GraphicsOptions& options)
      : in_(in), options_(options) {}

  // The patched file, or empty if `in` doesn't parse. `changed`: values set.
  std::vector<uint8_t> Run(int& changed) {
    changed = 0;
    const int32_t files = I32();
    for (int32_t f = 0; ok_ && f < files; ++f) {
      std::string file = String();
      const int32_t sections = I32();
      for (int32_t s = 0; ok_ && s < sections; ++s) {
        const std::string section = String();
        const bool settings = section == "SystemSettings";
        const bool streaming = section == "TextureStreaming";
        const bool input = section == "Engine.PlayerInput";
        const int32_t keys = I32();
        for (int32_t k = 0; ok_ && k < keys; ++k) {
          const std::string key = String();
          const size_t value_at = pos_;
          const std::string value = String();
          if (!ok_ || !(settings || streaming || input)) continue;
          const std::string replacement =
              input ? (key == "Bindings" ? StickDeadZone(value, options_.stick_deadzone)
                                         : std::string())
              : streaming ? (key == "PoolSize" && options_.texture_pool_mb
                                 ? std::to_string(options_.texture_pool_mb)
                                 : std::string())
                          : Replacement(key, value);
          if (replacement.empty() || replacement == value) continue;
          // Replace the value just copied, in the same encoding (this
          // game's strings are UTF-16).
          const bool wide = int32_t(uint32_t(in_[value_at]) << 24) < 0;
          out_.resize(out_.size() - (pos_ - value_at));
          const int32_t length = int32_t(replacement.size() + 1);  // with its zero
          PutI32(wide ? -length : length);
          for (size_t i = 0; i <= replacement.size(); ++i) {
            out_.push_back(i < replacement.size() ? uint8_t(replacement[i]) : 0);
            if (wide) out_.push_back(0);
          }
          ++changed;
        }
      }
    }
    if (!ok_ || pos_ != in_.size()) return {};
    return std::move(out_);
  }

 private:
  // The value to give `key`, or "" to leave it.
  std::string Replacement(std::string_view key, std::string_view value) const {
    for (size_t e = 0; e < kGraphicsEffectCount; ++e) {
      if (!(options_.effects_off & (1u << e))) continue;
      for (const char* name : kGraphicsEffects[e].ini_keys) {
        if (name && key == name) return "False";
      }
    }
    for (size_t q = 0; q < kGraphicsQualityCount; ++q) {
      if (options_.quality[q] == kQualityHigh) continue;
      std::string v = QualityValue(q, options_.quality[q], key, value);
      if (!v.empty()) return v;
    }
    return {};
  }
  // Reads (and copies) a big-endian i32.
  int32_t I32() {
    if (!ok_ || pos_ + 4 > in_.size()) {
      ok_ = false;
      return 0;
    }
    const uint32_t v = uint32_t(in_[pos_]) << 24 | uint32_t(in_[pos_ + 1]) << 16 |
                       uint32_t(in_[pos_ + 2]) << 8 | in_[pos_ + 3];
    Copy(4);
    return int32_t(v);
  }
  void PutI32(int32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out_.push_back(uint8_t(uint32_t(v) >> shift));
  }
  void Copy(size_t n) {
    out_.insert(out_.end(), in_.begin() + pos_, in_.begin() + pos_ + n);
    pos_ += n;
  }
  // Reads (and copies) an FString; returns its text (UTF-16 narrowed: only
  // ASCII names are looked for).
  std::string String() {
    const int32_t n = I32();
    if (!ok_) return {};
    const size_t bytes = n >= 0 ? size_t(n) : size_t(-int64_t(n)) * 2;
    if (bytes > in_.size() - pos_) {
      ok_ = false;
      return {};
    }
    std::string text;
    if (n > 0) {
      text.assign(reinterpret_cast<const char*>(in_.data() + pos_), size_t(n));
    } else {
      for (size_t i = 0; i + 1 < bytes; i += 2) {
        const uint16_t unit = uint16_t(in_[pos_ + i] | in_[pos_ + i + 1] << 8);
        text.push_back(unit < 0x80 ? char(unit) : '?');
      }
    }
    while (!text.empty() && text.back() == '\0') text.pop_back();
    Copy(bytes);
    return text;
  }

  const std::vector<uint8_t>& in_;
  const GraphicsOptions options_;
  std::vector<uint8_t> out_;
  size_t pos_ = 0;
  bool ok_ = true;
};

}  // namespace

void ApplyGraphicsEffects(rex::Runtime* runtime, const GraphicsOptions& settings,
                          uint32_t language) {
  namespace fs = std::filesystem;
  GraphicsOptions options = settings;
  // ASURA_TEXTURE_POOL=<MB>: the game's texture streaming pool (160 MB).
  if (const char* env = std::getenv("ASURA_TEXTURE_POOL"); env && *env) {
    options.texture_pool_mb = uint16_t(std::strtoul(env, nullptr, 10));
  }
  if (options.IsDefault() || !runtime) return;
  const fs::path cooked = runtime->game_data_root() / "BCGame" / "CookedXbox360";
  const fs::path cache = asura::ui::GameCacheRoot();
  std::error_code ec;
  if (cache.empty() || !fs::is_directory(cooked, ec)) {
    REXLOG_WARN("Graphics effects: no {} or cache folder", cooked.string());
    return;
  }
  // Rebuilt each start: the settings or the game folder may have changed.
  const fs::path folder = cache / "config";
  fs::remove_all(folder, ec);
  fs::create_directories(folder, ec);
  std::vector<std::string> patched;
  int changed_total = 0;
  for (const auto& entry : fs::directory_iterator(cooked, ec)) {
    const std::string name = entry.path().filename().string();
    if (name.rfind("Coalesced_", 0) != 0 || entry.path().extension() != ".bin") continue;
    // A translation's copy when it has one (it is in the game's place now).
    std::ifstream in(asura::ui::GameFileFor(runtime->game_data_root(), language,
                                            fs::path("BCGame") / "CookedXbox360" / name),
                     std::ios::binary);
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
    int changed = 0;
    const std::vector<uint8_t> out = Patcher(data, options).Run(changed);
    if (out.empty()) {
      REXLOG_WARN("Graphics effects: cannot read {}, left as it is", name);
      continue;
    }
    std::ofstream file(folder / name, std::ios::binary);
    file.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    if (!file) {
      REXLOG_WARN("Graphics effects: cannot write {}", (folder / name).string());
      continue;
    }
    patched.push_back(name);
    changed_total += changed;
  }
  const size_t replaced =
      ReplaceGameFiles(runtime, "\\Device\\AsuraConfig", folder, "BCGame\\CookedXbox360", patched);
  std::string names;
  for (size_t q = 0; q < kGraphicsQualityCount; ++q) {
    if (options.quality[q] == kQualityHigh) continue;
    names += std::string(names.empty() ? "" : ", ") + kGraphicsQualities[q].key + " " +
             kQualityNames[options.quality[q]];
  }
  if (options.texture_pool_mb) {
    names += std::string(names.empty() ? "" : ", ") + "texture pool " +
             std::to_string(options.texture_pool_mb) + " MB";
  }
  if (options.stick_deadzone[0] >= 0 || options.stick_deadzone[1] >= 0) {
    char text[64];
    std::snprintf(text, sizeof(text), "stick dead zones %.2f / %.2f",
                  double(options.stick_deadzone[0]), double(options.stick_deadzone[1]));
    names += std::string(names.empty() ? "" : ", ") + text;
  }
  for (size_t e = 0; e < kGraphicsEffectCount; ++e) {
    if (options.effects_off & (1u << e)) {
      names += std::string(names.empty() ? "" : ", ") + kGraphicsEffects[e].key + " off";
    }
  }
  REXLOG_INFO("Graphics options: {} ({} settings in {} config files)", names, changed_total,
              replaced);
}

}  // namespace asura::game
