#include "shader_cache.h"

#include <algorithm>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "mantra_log.h"
#include "shader_key.h"
#include "../platform/platform.h"

namespace mantra {

std::filesystem::path ShaderCache::DefaultPath() {
  if (const char* env = std::getenv("MANTRA_SHADER_CACHE"); env && *env) {
    return env;
  }
  const std::filesystem::path base = asura::platform::CacheDir();
  return base.empty() ? base : base / "mantra_shaders.mshc";
}

ShaderCache::~ShaderCache() { Release(); }

ShaderCache& ShaderCache::operator=(ShaderCache&& other) noexcept {
  if (this == &other) return *this;
  Release();
  buffer_ = std::move(other.buffer_);
  mapping_ = std::exchange(other.mapping_, nullptr);
  mapping_size_ = std::exchange(other.mapping_size_, 0);
  bytes_ = std::exchange(other.bytes_, nullptr);
  size_ = std::exchange(other.size_, 0);
  version_ = std::exchange(other.version_, 0);
  entries_ = std::move(other.entries_);
  blobs_ = std::exchange(other.blobs_, nullptr);
  blobs_size_ = std::exchange(other.blobs_size_, 0);
  by_exact_ = std::move(other.by_exact_);
  by_normalized_ = std::move(other.by_normalized_);
  other.entries_.clear();
  other.by_exact_.clear();
  other.by_normalized_.clear();
  return *this;
}

void ShaderCache::Release() {
#if !defined(_WIN32)
  if (mapping_) munmap(mapping_, mapping_size_);
#endif
  mapping_ = nullptr;
  mapping_size_ = 0;
  buffer_.clear();
  buffer_.shrink_to_fit();
  bytes_ = nullptr;
  size_ = 0;
  blobs_ = nullptr;
  blobs_size_ = 0;
}

bool ShaderCache::Load(const std::filesystem::path& path) {
  using namespace shader_cache;
  entries_.clear();
  by_exact_.clear();
  by_normalized_.clear();
  Release();

#if !defined(_WIN32)
  if (const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0) {
    struct stat st {};
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
      void* mapping = mmap(nullptr, size_t(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
      if (mapping != MAP_FAILED) {
        // Shaders are looked up one at a time, all over the file.
        madvise(mapping, size_t(st.st_size), MADV_RANDOM);
        mapping_ = mapping;
        mapping_size_ = size_ = size_t(st.st_size);
        bytes_ = static_cast<const uint8_t*>(mapping);
      }
    }
    close(fd);
  }
#endif
  if (!bytes_) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
      return false;
    }
    // One read: the cache is hundreds of MB, and a byte-wise copy took seconds.
    const std::streamoff length = file.tellg();
    if (length < 0) {
      return false;
    }
    buffer_.resize(size_t(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(buffer_.data()), length)) {
      buffer_.clear();
      return false;
    }
    bytes_ = buffer_.data();
    size_ = buffer_.size();
  }

  CacheHeader header;
  if (size_ < sizeof(header)) {
    MANTRA_WARN("shader cache {} is truncated", path.string());
    return false;
  }
  std::memcpy(&header, bytes_, sizeof(header));
  if (std::memcmp(header.magic, kMagic, 4) || header.version < kMinVersion || header.version > kVersion) {
    MANTRA_WARN("shader cache {} has an unknown format (version {}); rerun mantra_shadergen",
                path.string(), header.version);
    return false;
  }
  version_ = header.version;
  const size_t table_end = sizeof(header) + size_t(header.entry_count) * sizeof(CacheEntry);
  if (table_end > size_) {
    MANTRA_WARN("shader cache {} is truncated", path.string());
    return false;
  }
  entries_.resize(header.entry_count);
  std::memcpy(entries_.data(), bytes_ + sizeof(header),
              entries_.size() * sizeof(CacheEntry));
  blobs_ = bytes_ + table_end;
  blobs_size_ = size_ - table_end;

  for (size_t i = 0; i < entries_.size(); ++i) {
    const CacheEntry& e = entries_[i];
    const bool vs = !(e.flags & kEntryPixelShader);
    const uint64_t swizzle_words =
        (version_ >= 7 && vs ? e.vertex_element_count : 0) +
        (version_ >= 9 && vs ? e.export_count : 0);
    if (!(e.flags & kEntryFailed) &&
        (uint64_t(e.spirv_offset) + e.spirv_size > blobs_size_ ||
         uint64_t(e.vertex_elements_offset) +
                 (uint64_t(e.vertex_element_count) + e.export_count + swizzle_words) * 4 >
             blobs_size_)) {
      MANTRA_WARN("shader cache {}: entry {} points past the end", path.string(), i);
      entries_.clear();
      by_exact_.clear();
      by_normalized_.clear();
      return false;
    }
    by_exact_.emplace(e.exact_hash, i);
    if (!(e.flags & (kEntryFailed | kEntryPixelShader))) {
      by_normalized_[e.normalized_hash].push_back(i);
    }
  }
  return true;
}

ShaderCache::Lookup ShaderCache::Find(const void* microcode_be, size_t byte_count,
                                      bool is_pixel) const {
  using namespace shader_cache;
  Lookup result;
  if (entries_.empty()) {
    return result;
  }
  auto make = [&](size_t index, Match match) {
    const CacheEntry& e = entries_[index];
    result.entry = &e;
    if (e.flags & kEntryFailed) {
      result.match = Match::kFailed;
    } else {
      result.match = match;
      result.spirv = {blobs_ + e.spirv_offset, e.spirv_size};
      result.vertex_elements.resize(e.vertex_element_count);
      std::memcpy(result.vertex_elements.data(), blobs_ + e.vertex_elements_offset,
                  e.vertex_element_count * sizeof(uint32_t));
      result.exports.resize(e.export_count);
      std::memcpy(result.exports.data(),
                  blobs_ + e.vertex_elements_offset + e.vertex_element_count * sizeof(uint32_t),
                  e.export_count * sizeof(uint32_t));
      if (version_ >= 7 && !(e.flags & kEntryPixelShader)) {
        result.container_formats = version_ >= 10;
        result.legacy_exports = version_ < 11;
        result.vertex_swizzles.resize(e.vertex_element_count);
        std::memcpy(result.vertex_swizzles.data(),
                    blobs_ + e.vertex_elements_offset +
                        (e.vertex_element_count + e.export_count) * sizeof(uint32_t),
                    e.vertex_element_count * sizeof(uint32_t));
      }
    }
    return result;
  };
  if (auto it = by_exact_.find(shader_key::ExactHash(microcode_be, byte_count));
      it != by_exact_.end()) {
    return make(it->second, Match::kExact);
  }
  if (!is_pixel) {
    if (auto it = by_normalized_.find(shader_key::NormalizedHash(microcode_be, byte_count));
        it != by_normalized_.end()) {
      const std::vector<size_t>& candidates = it->second;
      if (candidates.size() == 1) {
        return make(candidates[0], Match::kNormalized);
      }
      // An output the translation doesn't write would leave the pixel
      // shader's input undefined (e.g. a texture coordinate of 0).
      std::vector<uint32_t> runtime_signatures;
      const std::vector<uint32_t> runtime =
          shader_key::InterpolatorExports(microcode_be, byte_count, &runtime_signatures,
                                          version_ < 11);
      // v9: the game shader whose exports compute the same as the runtime
      // code's (only their registers renumbered). The first one that merely
      // exports to every register can compute something else: the UI text
      // vertex shader got a candidate exporting colour .xyz (alpha 0).
      if (version_ >= 9) {
        for (size_t index : candidates) {
          const CacheEntry& e = entries_[index];
          const auto* words = reinterpret_cast<const uint32_t*>(blobs_ + e.vertex_elements_offset) +
                              e.vertex_element_count;
          const std::span<const uint32_t> exports(words, e.export_count);
          const std::span<const uint32_t> signatures(
              words + e.export_count + e.vertex_element_count, e.export_count);
          bool same = true;
          for (size_t r = 0; r < runtime.size() && same; ++r) {
            same = false;
            for (size_t t = 0; t < exports.size(); ++t) {
              if ((exports[t] & ~0xFu) == (runtime[r] & ~0xFu) &&
                  signatures[t] == runtime_signatures[r]) {
                same = true;
                break;
              }
            }
          }
          if (same) {
            result.candidates = uint32_t(candidates.size());
            return make(index, Match::kNormalized);
          }
        }
      }
      for (size_t index : candidates) {
        const CacheEntry& e = entries_[index];
        const auto* exports = reinterpret_cast<const uint32_t*>(
            blobs_ + e.vertex_elements_offset + e.vertex_element_count * sizeof(uint32_t));
        const std::span<const uint32_t> translated(exports, e.export_count);
        const bool covers = std::all_of(runtime.begin(), runtime.end(), [&](uint32_t r) {
          return std::any_of(translated.begin(), translated.end(),
                             [&](uint32_t t) { return (t & ~0xFu) == (r & ~0xFu); });
        });
        if (covers) {
          result.candidates = uint32_t(candidates.size());
          return make(index, Match::kNormalized);
        }
      }
      result.candidates = uint32_t(candidates.size());
      result.uncovered = true;
      return make(candidates[0], Match::kNormalized);
    }
  }
  return result;
}

}  // namespace mantra
