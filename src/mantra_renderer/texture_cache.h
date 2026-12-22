#pragma once
// Guest textures for the translated shaders.
//
// A texture is identified by the parts of its fetch constant that describe
// the data (address, size, format, tiling, mips); sampler state and the
// swizzle are applied separately (VkSampler, image view component mapping).
//
// Loading: the guest data is copied with the fetch constant's endian swap,
// untiled on the CPU (texture_util's guest layout and tiled addressing, the
// same math as the SDK's texture cache) into ring staging space, and copied
// into a device-local image. The guest pages are write-watched through the
// buffer cache; a CPU write makes the next use reload the texture in place.
// Textures the CPU rewrites every frame (video) are hashed per submission
// instead of watched, since every watched write costs a page fault.
//
// Resolve destinations are rendered on the GPU (ResolvedSurfaces) and never
// written back to guest memory, so a texture at a resolve address samples the
// resolved surface instead, unless the CPU wrote the memory after the resolve.
//
// Formats Vulkan has no match for are decoded on the CPU while untiling
// (CTX1, DXT3A, 10:11:11 / 11:11:10, 24:8 depth, 4:2:2 YUV). Stacked 2D
// textures only use layer 0: the translated shaders sample Texture2D.
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <rex/graphics/xenos.h>
#include <rex/ui/vulkan/api.h>

#include "vk_image.h"
#include "worker_pool.h"

namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace mantra {

class BufferCache;
class ResolvedSurfaces;
struct ResolvedSurface;

class TextureCache {
 public:
  // What the cache needs from the command processor while loading.
  class Host {
   public:
    // Staging space in the upload ring; may submit to make room (so fetch the
    // command buffer only afterwards). nullptr on failure.
    virtual uint8_t* AllocateStaging(uint32_t size, VkBuffer& buffer, VkDeviceSize& offset) = 0;
    // The current command buffer, outside dynamic rendering.
    virtual VkCommandBuffer BeginTransferCommands() = 0;
    // A command buffer that runs before the current one's commands in the
    // same submission (doesn't end a render pass); null: not available.
    virtual VkCommandBuffer BeginUploadCommands() = 0;
    virtual uint64_t CurrentSubmission() const = 0;

   protected:
    ~Host() = default;
  };

  enum Dimension : uint32_t { k2D = 0, k3D = 1, kCube = 2 };
  struct Binding {
    VkImageView view = VK_NULL_HANDLE;  // null: use the placeholder
    VkSampler sampler = VK_NULL_HANDLE;
    Dimension dimension = k2D;
    // Extra 2^n the shader applies to the fetch (mantraExpAdjust): 16-bit
    // fixed-point resolves are stored / 32 and read back in range.
    int32_t exp_bias = 0;
    uint32_t width = 0, height = 0;  // guest texels (diagnostics)
    bool from_resolve = false;       // a resolved surface (a render target's picture)
    // From a resolve, for the upscaler: the image `view` shows, a serial of
    // its contents, the view's format, its size in host pixels and its
    // render scale (kScaleOne units).
    VkImage image = VK_NULL_HANDLE;
    uint64_t writes = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t host_width = 0, host_height = 0;
    Scale rscale;
  };

  struct Stats {
    uint64_t loads = 0;           // textures (re)loaded from guest memory
    uint64_t early_loads = 0;     // of those, recorded ahead of the frame's commands
    uint64_t reloads = 0;         // of those, after a CPU write
    uint64_t unchanged_writes = 0;  // CPU writes that left the data as it was (no reload)
    uint64_t load_bytes = 0;      // guest bytes read
    uint64_t resolved_binds = 0;  // bound from a resolved surface
    uint64_t resolved_direct = 0;  // of those, sampling the surface itself
    uint64_t resolved_copies = 0;  // surface-to-texture copies recorded
    uint64_t resolve_mismatches = 0;  // resolved surface not copyable (format): memory used
    uint64_t unsupported = 0;     // format/dimension not handled (placeholder)
    uint64_t failures = 0;        // creation/staging failures (placeholder)
    uint64_t halved = 0;          // loads at a lower resolution (MANTRA_TEXTURE_RESOLUTION)
    uint64_t volatile_marks = 0;  // textures switched from page watching to hashing
    uint64_t volatile_hashes = 0; // guest data hashes of volatile textures
    uint64_t evictions = 0;       // textures freed by Trim (over budget)
    uint64_t evicted_bytes = 0;
    // Time spent in loads from guest memory (whole load, and its steps).
    uint64_t load_ns = 0, watch_ns = 0, hash_ns = 0, swap_ns = 0, untile_ns = 0;
    uint64_t staging_wait_ns = 0;  // allocating staging (may wait for the GPU)
  };

  bool Initialize(const rex::ui::vulkan::VulkanDevice* device, BufferCache* watcher,
                  ResolvedSurfaces* resolved);
  void Shutdown();

  // The view and sampler for a texture fetch constant, loading it if needed.
  Binding Get(const rex::graphics::xenos::xe_gpu_texture_fetch_t& fetch, Host& host);

  // A resolve wrote `address` on the GPU: textures there use the resolved
  // surface until the CPU writes the memory.
  void NoteResolve(uint32_t address, uint32_t length);

  // Once per guest frame, outside any draw: frees retired images the GPU is
  // done with, and evicts the least recently used textures while the cache
  // is over its memory budget (MANTRA_TEXTURE_BUDGET_MB; smaller on Android,
  // and halved while the system is low on memory). Mali shares system RAM:
  // an unbounded cache ran a 3.7 GB phone out of memory (device lost).
  void Trim(uint64_t completed_submission, uint64_t current_submission);

  const Stats& stats() const { return stats_; }
  // The load helpers, lent to other CPU-heavy render-thread work (memexport).
  WorkerPool& workers() { return workers_; }
  size_t size() const { return textures_.size(); }
  uint64_t bytes() const { return texture_bytes_; }
  uint64_t retired_bytes() const { return retired_bytes_; }
  uint64_t budget() const { return budget_; }
  uint32_t sampler_count() const { return uint32_t(samplers_.size()); }

 private:
  struct Key {
    uint32_t words[6];
    bool operator==(const Key& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
  };
  struct KeyHash {
    size_t operator()(const Key& key) const;
  };
  struct Texture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    Dimension dimension = k2D;
    // A stacked 2D texture (guest 2D tiling per slice) hosted as a 3D image:
    // games sample them with tfetch3D (color-grading LUTs, for example).
    bool stacked = false;
    uint32_t width = 0, height = 0, depth = 1, layers = 1, levels = 1;
    // Copies of resolved surfaces are at the render scale (width/height stay
    // guest texels); textures loaded from memory are 8 (1x).
    Scale rscale;
    uint8_t decode = 0;     // how guest blocks become host texels
    uint8_t host_bpb = 0;   // bytes per host block
    // Host channel holding each guest component (X, Y, Z, W), as
    // VkComponentSwizzle values; components past `component_count` repeat
    // the last one.
    uint8_t channels[4] = {};
    uint32_t component_count = 4;
    bool initialized = false;  // has contents (SHADER_READ_ONLY_OPTIMAL)
    bool unsupported = false;
    // Guest data watched for CPU writes.
    uint32_t base_start = 0, base_length = 0, mip_start = 0, mip_length = 0;
    uint32_t epoch = 0, base_checked = 0, mip_checked = 0;
    // MANTRA_TEXTURE_HASH_CHECK: hash of the guest data when loaded, and a
    // bind counter for spacing the rechecks.
    uint64_t content_hash = 0;
    uint32_t hash_check_counter = 0;
    // Might be one of texture_swap's originals (a DXT5 one-level texture of
    // a swap's size), and the swap generation it was loaded at: a change
    // reloads it.
    bool swap_candidate = false;
    uint32_t swap_generation = 0;
    // Data the CPU rewrites every frame (video frames) is not page-watched:
    // each write would fault, and the SDK's fault path is slow. Such a texture
    // is hashed once per submission instead, and watched again after it stays
    // unchanged for a while. `quick_reloads` counts CPU-write reloads at most
    // kVolatileGap submissions apart.
    bool volatile_data = false;
    uint8_t quick_reloads = 0;
    uint32_t unchanged_hashes = 0;
    uint64_t last_reload_submission = 0;
    uint64_t hashed_submission = ~uint64_t(0);
    // When copied from a resolved surface: which one, and its write count.
    VkImage resolved_image = VK_NULL_HANDLE;
    uint64_t resolved_writes = 0;
    std::unordered_map<uint32_t, VkImageView> views;  // by packed swizzle
    uint64_t bytes = 0;      // device memory of `image`
    uint64_t last_used = 0;  // submission that last bound it
    // Lower texture resolution: levels dropped at the last load, and the most
    // this texture can drop (0: never dropped; not a decoded BC texture).
    uint8_t drop = 0, max_drop = 0;
  };
  struct ResolveRecord {
    uint32_t length = 0;
    uint32_t epoch = 0;
    uint32_t checked = 0;
  };

  static constexpr uint8_t kVolatileReloads = 4;   // quick reloads before hashing
  static constexpr uint64_t kVolatileGap = 8;       // submissions
  static constexpr uint32_t kVolatileSettle = 240;  // unchanged hashes before watching again

  bool CreateImage(Texture& texture);
  uint64_t GuestDataHash(const Texture& texture) const;
  // `previously_used`: the texture's last_used before this bind.
  bool LoadFromMemory(Texture& texture, uint64_t previously_used,
                      const rex::graphics::xenos::xe_gpu_texture_fetch_t& fetch,
                      Host& host);
  // Makes the resolved surface at `address` readable as `texture`: sampled
  // directly (`direct` set) when it has the texture's format and size, else
  // copied into the texture's image.
  bool CopyFromResolved(Texture& texture, const rex::graphics::xenos::xe_gpu_texture_fetch_t& fetch,
                        uint32_t address, Host& host, ResolvedSurface*& direct);
  VkImageView GetView(Texture& texture, uint32_t swizzle);
  VkImageView GetSurfaceView(ResolvedSurface& surface, const Texture& texture, uint32_t swizzle);
  VkImageViewCreateInfo ViewInfo(const Texture& texture, VkImage image, uint32_t swizzle) const;
  VkSampler GetSampler(const rex::graphics::xenos::xe_gpu_texture_fetch_t& fetch);
  // The resolved surface backing `address`, if still newer than the memory.
  bool ResolvedValid(uint32_t address);

  const rex::ui::vulkan::VulkanDevice* device_ = nullptr;
  BufferCache* watcher_ = nullptr;
  PFN_vkCmdCopyImage cmd_copy_image_ = nullptr;
  uint8_t bc_support_ = 0;  // BcSupportBits: BC formats sampled as they are
  // Lower texture resolution (Initialize, MANTRA_TEXTURE_RESOLUTION): decoded
  // BC textures load this many levels down, never below kDropMinSize.
  static constexpr uint32_t kMaxDropLevels = 3;
  static constexpr uint32_t kDropMinSize = 128;
  uint32_t texture_drop_levels_ = 0;
  // Automatic (the default): starts at full size and drops a level when the
  // cache can't stay in its budget (the scene's textures don't fit), back up
  // after a long while with plenty of room. Textures loaded at another level
  // reload when next bound, a few per submission.
  bool auto_drop_ = false;
  uint64_t next_drop_change_ = 0;  // submission
  uint64_t roomy_since_ = 0;       // submission; 0: not roomy
  uint64_t drop_reload_submission_ = 0;
  uint32_t drop_reloads_ = 0;  // in drop_reload_submission_
  static constexpr uint32_t kDropReloadsPerSubmission = 8;
  ResolvedSurfaces* resolved_ = nullptr;
  std::unordered_map<Key, std::unique_ptr<Texture>, KeyHash> textures_;
  // Images replaced when a texture changes between a resolve copy (render
  // scale) and memory (1x); in-flight frames may still use them, so Trim
  // frees them once `submission` has completed.
  struct RetiredImage {
    VkImage image;
    VkDeviceMemory memory;
    std::vector<VkImageView> views;
    uint64_t bytes;
    uint64_t submission;
  };
  void DestroyImage(VkImage image, VkDeviceMemory memory, const std::vector<VkImageView>& views);
  uint64_t current_submission_ = 0;  // as of the last Get
  uint64_t texture_bytes_ = 0, retired_bytes_ = 0;
  uint64_t budget_ = 0;  // bytes; 0 until Initialize
  uint64_t next_memory_check_ = 0;  // submission of the next system memory check
  bool low_memory_ = false;
  std::vector<RetiredImage> retired_images_;
  void RetireImage(Texture& texture);
  std::unordered_map<uint64_t, VkSampler> samplers_;
  std::unordered_map<uint32_t, ResolveRecord> resolves_;
  std::vector<uint8_t> swapped_base_, swapped_mips_;
  // Untiled levels, built in cached memory and copied to staging in one go
  // (staging is write-combined: small scattered writes to it are slow).
  std::vector<uint8_t> untiled_;
  // Helpers for swapping / untiling / decoding large loads
  // (MANTRA_TEXTURE_THREADS; 0 = render thread only).
  WorkerPool workers_;
  uint64_t unsupported_logged_ = 0;  // guest formats already reported
  Stats stats_;
};

}  // namespace mantra
