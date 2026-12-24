#include "draw_pipelines.h"
#include "mantra_log.h"
#include "fault_context.h"
#include "../platform/platform.h"


#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include <xxhash.h>

#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/util.h>

namespace mantra {

namespace {

// SPIR-V compiled at build time by glslc (see CMakeLists.txt).
const uint32_t kRectListGs[] = {
#include "rect_list.geom.inc"
};

std::mutex g_create_mutex;
std::atomic<bool> g_serial_creation{false};

// The pipeline this thread is building, for DrawPipelines::OnFault. A fault
// inside the driver leaves it set (the destructor never runs).
struct Building {
  uint64_t id = 0, vs = 0, ps = 0;
};
thread_local Building g_building;

class BuildingScope {
 public:
  BuildingScope(uint64_t id, uint64_t vs, uint64_t ps) { g_building = {id, vs, ps}; }
  ~BuildingScope() { g_building = {}; }
  BuildingScope(const BuildingScope&) = delete;
  BuildingScope& operator=(const BuildingScope&) = delete;
};

}  // namespace

std::unique_lock<std::mutex> LockPipelineCreation() {
  if (!g_serial_creation.load(std::memory_order_relaxed)) return {};
  return std::unique_lock<std::mutex>(g_create_mutex);
}

size_t DrawPipelines::KeyHash::operator()(const PipelineKey& key) const {
  return size_t(XXH3_64bits(&key, sizeof(key)));
}

bool DrawPipelines::Initialize(const rex::ui::vulkan::VulkanDevice* device,
                               VkPipelineLayout layout, RenderingBackend* rendering) {
  device_ = device;
  rendering_ = rendering;
  layout_ = layout;
  // Rectangle lists through a geometry shader, else expanded on the CPU.
  // Mali has no geometry shader hardware: its driver emulates them (extra
  // hidden GPU work and memory), so Mali uses the CPU path by default.
  // MANTRA_NO_GEOMETRY_SHADER=1 forces the CPU path, =0 the geometry shader.
  const char* no_gs = std::getenv("MANTRA_NO_GEOMETRY_SHADER");
  constexpr uint32_t kVendorArm = 0x13B5;
  const bool skip_gs = no_gs && *no_gs ? *no_gs == '1'
                                       : device->properties().vendorID == kVendorArm;
  if (device->properties().geometryShader && !skip_gs) {
    rect_list_gs_ =
        rex::ui::vulkan::util::CreateShaderModule(device, kRectListGs, sizeof(kRectListGs));
  }
  // Features the SDK's device check wants but mantra works without (Mali,
  // PanVK): named once in the log, so reports from such GPUs stand out.
  const auto& features = device->properties();
  std::string missing;
  auto note = [&](bool have, const char* name) {
    if (!have) missing += std::string(missing.empty() ? "" : ", ") + name;
  };
  note(rect_list_gs_ != VK_NULL_HANDLE,
       device->properties().geometryShader ? "geometryShader (turned off)" : "geometryShader");
  note(features.vertexPipelineStoresAndAtomics, "vertexPipelineStoresAndAtomics");
  note(features.fillModeNonSolid, "fillModeNonSolid");
  if (!missing.empty()) {
    MANTRA_WARN("experimental: the GPU lacks {}; running with fallbacks (rectangle lists "
                "expanded on the CPU, wireframe drawn solid)",
                missing);
  }
  // AMD's Windows driver (amdvlk64.dll) faulted reading address 0x8 on one
  // of our pipeline threads while another built a pipeline too (RX 6600 XT,
  // RX 6800 reports, right after a cutscene, when many pipelines are new).
  // Build them one at a time there; still off the GPU thread.
  // MANTRA_SERIAL_PIPELINES=1 forces it, =0 turns it off.
  const char* serial = std::getenv("MANTRA_SERIAL_PIPELINES");
  const bool serial_creation =
      serial && *serial ? *serial == '1'
                        : device->properties().driverID == VK_DRIVER_ID_AMD_PROPRIETARY;
  g_serial_creation = serial_creation;
  if (serial_creation) MANTRA_INFO("pipelines: built one at a time (driver workaround)");
  const char* env = std::getenv("MANTRA_ASYNC_PIPELINES");
  async_enabled_ = !(env && *env == '0');
  if (async_enabled_) {
    for (int i = 0; i < 2; ++i) async_threads_.emplace_back([this] { AsyncWorker(); });
  }
  return true;
}

void DrawPipelines::Shutdown() {
  if (!device_) {
    return;
  }
  StopWarmUp();
  {
    std::lock_guard<std::mutex> lock(warm_mutex_);
    async_stop_ = true;
    async_queue_.clear();
  }
  async_cv_.notify_all();
  for (std::thread& t : async_threads_) {
    if (t.joinable()) t.join();
  }
  async_threads_.clear();
  if (save_thread_.joinable()) save_thread_.join();
  if (cache_ && cache_changes_.load() != cache_saved_changes_) {
    SaveCache();
  }
  const auto& dfn = device_->functions();
  const VkDevice device = device_->device();
  for (auto& [key, pipeline] : pipelines_) {
    if (pipeline) dfn.vkDestroyPipeline(device, pipeline, nullptr);
  }
  pipelines_.clear();
  for (auto& [key, pipeline] : warm_ready_) {
    if (pipeline) dfn.vkDestroyPipeline(device, pipeline, nullptr);
  }
  warm_ready_.clear();
  warm_keys_.clear();
  if (cache_) {
    destroy_cache_(device, cache_, nullptr);
    cache_ = VK_NULL_HANDLE;
  }
  if (rect_list_gs_) {
    dfn.vkDestroyShaderModule(device, rect_list_gs_, nullptr);
    rect_list_gs_ = VK_NULL_HANDLE;
  }
  device_ = nullptr;
}

VkPipeline DrawPipelines::Get(const PipelineKey& key, bool* pending) {
  if (auto it = pipelines_.find(key); it != pipelines_.end()) {
    return it->second;
  }
  const bool async = pending && async_enabled_;
  if (pending) *pending = false;
  VkPipeline pipeline = VK_NULL_HANDLE;
  bool found = false;
  if (!warm_keys_.empty() || async) {
    std::lock_guard<std::mutex> lock(warm_mutex_);
    if (auto it = warm_ready_.find(key); it != warm_ready_.end()) {
      pipeline = it->second;
      warm_ready_.erase(it);
      found = true;
      if (async_pending_.erase(key)) {
        ++async_created_;
        if (!pipeline) ++creation_failures_;
      } else {
        ++warm_hits_;
      }
    } else if (async) {
      // Not built yet: queue it once (if the warm-up is building the same
      // key, the second build is dropped when it lands) and skip the draw.
      if (async_pending_.emplace(key, 0).second) {
        async_queue_.push_back(key);
        async_cv_.notify_one();
      }
      ++pending_skips_;
      *pending = true;
      return VK_NULL_HANDLE;
    }
  }
  if (!found) {
    pipeline = Create(key);
    ++created_;
    if (!pipeline) {
      ++creation_failures_;
    }
  }
  pipelines_.emplace(key, pipeline);
  return pipeline;
}

void DrawPipelines::AsyncWorker() {
  for (;;) {
    PipelineKey key;
    {
      std::unique_lock<std::mutex> lock(warm_mutex_);
      async_cv_.wait(lock, [this] { return async_stop_ || !async_queue_.empty(); });
      if (async_stop_) return;
      key = async_queue_.front();
      async_queue_.pop_front();
      if (warm_ready_.count(key)) continue;  // warm-up built it meanwhile
    }
    const VkPipeline pipeline = Create(key);
    std::lock_guard<std::mutex> lock(warm_mutex_);
    // Failures land as VK_NULL_HANDLE so Get remembers them.
    if (!warm_ready_.emplace(key, pipeline).second && pipeline) {
      device_->functions().vkDestroyPipeline(device_->device(), pipeline, nullptr);
    }
  }
}

void DrawPipelines::OpenCache(const std::filesystem::path& path) {
  if (cache_ || !device_) {
    return;
  }
  const auto& ifn = device_->vulkan_instance()->functions();
  const VkDevice device = device_->device();
  auto create = reinterpret_cast<PFN_vkCreatePipelineCache>(
      ifn.vkGetDeviceProcAddr(device, "vkCreatePipelineCache"));
  destroy_cache_ = reinterpret_cast<PFN_vkDestroyPipelineCache>(
      ifn.vkGetDeviceProcAddr(device, "vkDestroyPipelineCache"));
  get_cache_data_ = reinterpret_cast<PFN_vkGetPipelineCacheData>(
      ifn.vkGetDeviceProcAddr(device, "vkGetPipelineCacheData"));
  if (!create || !destroy_cache_ || !get_cache_data_) {
    return;
  }
  std::vector<char> data;
  if (std::ifstream in(path, std::ios::binary); in) {
    data.assign(std::istreambuf_iterator<char>(in), {});
  }
  // The driver checks the header (vendor, device, cache UUID) and ignores
  // data it can't use.
  VkPipelineCacheCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  info.initialDataSize = data.size();
  info.pInitialData = data.empty() ? nullptr : data.data();
  if (create(device, &info, nullptr, &cache_) != VK_SUCCESS) {
    info.initialDataSize = 0;
    info.pInitialData = nullptr;
    if (create(device, &info, nullptr, &cache_) != VK_SUCCESS) {
      cache_ = VK_NULL_HANDLE;
      return;
    }
  }
  cache_path_ = path;
  MANTRA_INFO("pipeline cache: {} ({:.1f} MB)", path.string(), data.size() / 1048576.0);
}

void DrawPipelines::SaveCache() {
  const VkDevice device = device_->device();
  const uint64_t changes = cache_changes_.load();
  // Pipelines built meanwhile grow the cache between the size query and the
  // copy: the copy then returns VK_INCOMPLETE (Mesa warns "Insufficient
  // memory for pipeline cache data"). Ask again with room to spare.
  std::vector<char> data;
  size_t size = 0;
  VkResult result = VK_INCOMPLETE;
  // Reading the driver cache while a pipeline thread writes it is legal, but
  // keep it out of the way of builds where those are serialized (AMD).
  auto serial = LockPipelineCreation();
  for (int attempt = 0; attempt < 4 && result == VK_INCOMPLETE; ++attempt) {
    if (get_cache_data_(device, cache_, &size, nullptr) != VK_SUCCESS || !size) {
      return;
    }
    size += size / 8 + 65536;
    data.resize(size);
    result = get_cache_data_(device, cache_, &size, data.data());
  }
  if (serial.owns_lock()) serial.unlock();
  if (result != VK_SUCCESS) {
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(cache_path_.parent_path(), ec);
  const std::filesystem::path temp = cache_path_.string() + ".tmp";
  if (std::FILE* file = std::fopen(temp.string().c_str(), "wb")) {
    const bool ok = std::fwrite(data.data(), 1, size, file) == size;
    if (std::fclose(file) == 0 && ok) {
      std::filesystem::rename(temp, cache_path_, ec);
      if (!ec) cache_saved_changes_ = changes;
    }
  }
}

void DrawPipelines::SaveCacheIfChanged() {
  if (!cache_ || cache_changes_.load() == cache_saved_changes_) {
    return;
  }
  if (save_thread_.joinable()) {
    save_thread_.join();
  }
  save_thread_ = std::thread([this] { SaveCache(); });
}

void DrawPipelines::WarmUp(std::vector<PipelineKey> keys) {
  StopWarmUp();
  if (keys.empty()) {
    return;
  }
  warm_keys_ = std::move(keys);
  warm_next_ = 0;
  warm_done_ = 0;
  warm_stop_ = false;
  warm_start_ = std::chrono::steady_clock::now();
  const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
  const unsigned threads = std::clamp(cores / 2, 1u, 4u);
  for (unsigned i = 0; i < threads; ++i) {
    warm_threads_.emplace_back([this] { WarmWorker(); });
  }
  MANTRA_INFO("pipeline warm-up: building {} pipelines from earlier runs on {} threads",
              warm_keys_.size(), threads);
}

void DrawPipelines::WarmWorker() {
  // Below the game's threads: this only has to finish before it's needed.
  asura::platform::LowerThreadPriority();
  for (;;) {
    const size_t i = warm_next_.fetch_add(1);
    if (i >= warm_keys_.size() || warm_stop_.load(std::memory_order_relaxed)) {
      break;
    }
    const PipelineKey& key = warm_keys_[i];
    const VkPipeline pipeline = Create(key);
    if (pipeline) {
      std::lock_guard<std::mutex> lock(warm_mutex_);
      if (!warm_ready_.emplace(key, pipeline).second) {
        device_->functions().vkDestroyPipeline(device_->device(), pipeline, nullptr);
      }
    }
    if (warm_done_.fetch_add(1) + 1 == warm_keys_.size()) {
      MANTRA_INFO("pipeline warm-up: {} pipelines built in {:.0f} ms", warm_keys_.size(),
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                            warm_start_)
                      .count());
    }
  }
}

void DrawPipelines::StopWarmUp() {
  warm_stop_ = true;
  for (std::thread& t : warm_threads_) {
    if (t.joinable()) t.join();
  }
  warm_threads_.clear();
}

void DrawPipelines::NameModule(VkShaderModule module, uint64_t shader_hash) {
  if (!module) return;
  std::lock_guard<std::mutex> lock(ids_mutex_);
  module_names_[uint64_t(module)] = shader_hash;
}

DrawPipelines::StableId DrawPipelines::Identify(const PipelineKey& key) {
  StableId sid;
  auto name = [&](uint64_t module, uint64_t& hash) {
    if (!module) return true;
    auto it = module_names_.find(module);
    if (it == module_names_.end()) return false;
    hash = it->second;
    return true;
  };
  if (!name(key.vertex_module, sid.vs) || !name(key.pixel_module, sid.ps)) {
    return {};
  }
  PipelineKey stable = key;
  stable.vertex_module = sid.vs;
  stable.pixel_module = sid.ps;
  sid.id = XXH3_64bits(&stable, sizeof(stable));
  if (!sid.id) sid.id = 1;
  return sid;
}

void DrawPipelines::LoadSkipList(const std::filesystem::path& path, uint32_t driver_version) {
  std::lock_guard<std::mutex> lock(ids_mutex_);
  skip_path_ = path;
  driver_version_ = driver_version;
  skip_ids_.clear();
  std::ifstream in(path);
  if (!in) return;
  // "skip <id> vs <hash> ps <hash> driver <version>", all hex.
  std::string list;
  for (std::string line; std::getline(in, line);) {
    unsigned long long id = 0, vs = 0, ps = 0;
    unsigned version = 0;
    if (std::sscanf(line.c_str(), "skip %llx vs %llx ps %llx driver %x", &id, &vs, &ps,
                    &version) != 4 ||
        version != driver_version || !skip_ids_.insert(id).second) {
      continue;
    }
    list += fmt::format("{}VS {:016X} PS {:016X}", list.empty() ? "" : ", ", vs, ps);
  }
  if (!skip_ids_.empty()) {
    MANTRA_WARN("pipelines skipped, the driver crashed building them in an earlier run: {} "
                "({}; delete it to try them again)",
                list, path.string());
  }
}

bool DrawPipelines::OnFault() {
  const Building building = g_building;
  if (!building.id) {
    return false;
  }
  // No lock: the faulting thread may hold none of ours, but don't risk it.
  MANTRA_ERROR("  mantra was building a pipeline: VS {:016X} PS {:016X}; it is skipped from the "
               "next start on",
               building.vs, building.ps);
  if (!skip_path_.empty()) {
    if (std::FILE* file = std::fopen(skip_path_.string().c_str(), "a")) {
      std::fprintf(file, "skip %016llx vs %016llx ps %016llx driver %08x\n",
                   static_cast<unsigned long long>(building.id),
                   static_cast<unsigned long long>(building.vs),
                   static_cast<unsigned long long>(building.ps), driver_version_);
      std::fclose(file);
    }
  }
  return true;
}

VkPipeline DrawPipelines::Create(const PipelineKey& key) {
  const auto& dfn = device_->functions();
  StableId sid;
  {
    std::lock_guard<std::mutex> lock(ids_mutex_);
    sid = Identify(key);
    if (sid.id && skip_ids_.count(sid.id)) {
      MANTRA_DEBUG("pipeline VS {:016X} PS {:016X} not built (skip list)", sid.vs, sid.ps);
      return VK_NULL_HANDLE;
    }
  }
  const BuildingScope building(sid.id, sid.vs, sid.ps);

  VkSpecializationMapEntry spec_entry = {0, 0, sizeof(uint32_t)};
  VkSpecializationInfo spec_info = {1, &spec_entry, sizeof(key.spec_constants),
                                    &key.spec_constants};
  VkPipelineShaderStageCreateInfo stages[3] = {};
  uint32_t stage_count = 0;
  auto add_stage = [&](VkShaderStageFlagBits stage, uint64_t module, bool specialized) {
    VkPipelineShaderStageCreateInfo& s = stages[stage_count++];
    s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    s.stage = stage;
    s.module = VkShaderModule(module);
    s.pName = "main";
    s.pSpecializationInfo = specialized ? &spec_info : nullptr;
  };
  add_stage(VK_SHADER_STAGE_VERTEX_BIT, key.vertex_module, true);
  if (key.rect_list) {
    if (!rect_list_gs_) {
      return VK_NULL_HANDLE;
    }
    add_stage(VK_SHADER_STAGE_GEOMETRY_BIT, uint64_t(rect_list_gs_), false);
  }
  if (key.pixel_module) {
    add_stage(VK_SHADER_STAGE_FRAGMENT_BIT, key.pixel_module, true);
  }

  VkVertexInputBindingDescription bindings[kMaxVertexBindings];
  for (uint32_t i = 0; i < key.binding_count; ++i) {
    bindings[i] = {i, key.binding_strides[i], VK_VERTEX_INPUT_RATE_VERTEX};
  }
  VkVertexInputAttributeDescription attributes[kMaxVertexAttributes];
  for (uint32_t i = 0; i < key.attribute_count; ++i) {
    const auto& a = key.attributes[i];
    attributes[i] = {a.location, a.binding, VkFormat(a.format), a.offset};
  }
  VkPipelineVertexInputStateCreateInfo vertex_input = {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vertex_input.vertexBindingDescriptionCount = key.binding_count;
  vertex_input.pVertexBindingDescriptions = bindings;
  vertex_input.vertexAttributeDescriptionCount = key.attribute_count;
  vertex_input.pVertexAttributeDescriptions = attributes;

  VkPipelineInputAssemblyStateCreateInfo input_assembly = {
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  input_assembly.topology = VkPrimitiveTopology(key.topology);
  input_assembly.primitiveRestartEnable = key.primitive_restart;

  VkPipelineViewportStateCreateInfo viewport = {
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;

  VkPipelineRasterizationStateCreateInfo raster = {
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.polygonMode = VkPolygonMode(key.polygon_mode);
  raster.cullMode = key.cull_mode;
  raster.frontFace = VkFrontFace(key.front_face);
  raster.depthBiasEnable = key.depth_bias;
  raster.lineWidth = 1.0f;

  VkPipelineMultisampleStateCreateInfo multisample = {
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VkSampleCountFlagBits(key.sample_count);
  multisample.alphaToCoverageEnable = key.alpha_to_coverage;

  VkPipelineDepthStencilStateCreateInfo depth_stencil = {
      VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  depth_stencil.depthTestEnable = key.depth_test;
  depth_stencil.depthWriteEnable = key.depth_write;
  depth_stencil.depthCompareOp = VkCompareOp(key.depth_compare);
  depth_stencil.stencilTestEnable = key.stencil_test;
  auto stencil = [](const uint8_t ops[4]) {
    VkStencilOpState s = {};
    s.failOp = VkStencilOp(ops[0]);
    s.passOp = VkStencilOp(ops[1]);
    s.depthFailOp = VkStencilOp(ops[2]);
    s.compareOp = VkCompareOp(ops[3]);
    return s;
  };
  depth_stencil.front = stencil(key.stencil_front);
  depth_stencil.back = stencil(key.stencil_back);

  VkPipelineColorBlendAttachmentState blend[kMaxColorAttachments] = {};
  for (uint32_t i = 0; i < key.color_count; ++i) {
    const auto& b = key.blend[i];
    blend[i].blendEnable = b.enable;
    blend[i].srcColorBlendFactor = VkBlendFactor(b.src_color);
    blend[i].dstColorBlendFactor = VkBlendFactor(b.dst_color);
    blend[i].colorBlendOp = VkBlendOp(b.color_op);
    blend[i].srcAlphaBlendFactor = VkBlendFactor(b.src_alpha);
    blend[i].dstAlphaBlendFactor = VkBlendFactor(b.dst_alpha);
    blend[i].alphaBlendOp = VkBlendOp(b.alpha_op);
    blend[i].colorWriteMask = b.write_mask;
  }
  VkPipelineColorBlendStateCreateInfo color_blend = {
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  color_blend.attachmentCount = key.color_count;
  color_blend.pAttachments = blend;

  const VkDynamicState dynamic_states[] = {
      VK_DYNAMIC_STATE_VIEWPORT,           VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_DEPTH_BIAS,         VK_DYNAMIC_STATE_BLEND_CONSTANTS,
      VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
      VK_DYNAMIC_STATE_STENCIL_REFERENCE,
  };
  VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = uint32_t(std::size(dynamic_states));
  dynamic.pDynamicStates = dynamic_states;

  PassFormats formats;
  formats.color_count = key.color_count;
  for (uint32_t i = 0; i < key.color_count; ++i) {
    formats.color[i] = VkFormat(key.color_formats[i]);
  }
  formats.depth_stencil = VkFormat(key.depth_format);
  formats.samples = VkSampleCountFlagBits(key.sample_count);

  VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  PipelineTarget target;
  if (!rendering_->PreparePipeline(formats, info, target)) {
    return VK_NULL_HANDLE;
  }
  info.stageCount = stage_count;
  info.pStages = stages;
  info.pVertexInputState = &vertex_input;
  info.pInputAssemblyState = &input_assembly;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pDepthStencilState = &depth_stencil;
  info.pColorBlendState = &color_blend;
  info.pDynamicState = &dynamic;
  info.layout = layout_;

  VkPipeline pipeline = VK_NULL_HANDLE;
  VkResult result;
  {
    const auto serial = LockPipelineCreation();
    GpuStep step("vkCreateGraphicsPipelines");
    result = dfn.vkCreateGraphicsPipelines(device_->device(), cache_, 1, &info, nullptr, &pipeline);
  }
  // Again without the driver's cache, which may hold a bad entry for it
  // (Mali-G615: the title's "Press Start" text failed with -3 every run).
  const VkResult with_cache = result;
  if (result != VK_SUCCESS && cache_ != VK_NULL_HANDLE) {
    pipeline = VK_NULL_HANDLE;
    const auto serial = LockPipelineCreation();
    GpuStep step("vkCreateGraphicsPipelines (no cache)");
    result = dfn.vkCreateGraphicsPipelines(device_->device(), VK_NULL_HANDLE, 1, &info, nullptr,
                                           &pipeline);
    if (result == VK_SUCCESS) {
      MANTRA_WARN("vkCreateGraphicsPipelines failed ({}) with the driver's cache, built without it",
                  int32_t(with_cache));
    }
  }
  if (result != VK_SUCCESS) {
    std::string attributes;
    for (uint32_t i = 0; i < key.attribute_count; ++i) {
      const auto& a = key.attributes[i];
      attributes += fmt::format("{}{}:b{}+{} fmt {}", i ? ", " : "", a.location, a.binding,
                                a.offset, a.format);
    }
    std::string strides;
    for (uint32_t i = 0; i < key.binding_count; ++i) {
      strides += fmt::format("{}{}", i ? "/" : "", key.binding_strides[i]);
    }
    MANTRA_WARN("vkCreateGraphicsPipelines failed ({}{}): {} color (fmt {}), depth fmt {}, "
                "{} samples, topology {}{}, blend {} {}/{}/{} {}/{}/{} mask {:X}, "
                "strides {}, attributes {}",
                int32_t(result), cache_ != VK_NULL_HANDLE ? ", also without the driver's cache" : "",
                key.color_count, key.color_count ? key.color_formats[0] : 0, key.depth_format,
                key.sample_count, key.topology, key.rect_list ? " (rect list)" : "",
                key.blend[0].enable, key.blend[0].src_color, key.blend[0].dst_color,
                key.blend[0].color_op, key.blend[0].src_alpha, key.blend[0].dst_alpha,
                key.blend[0].alpha_op, key.blend[0].write_mask, strides, attributes);
    return VK_NULL_HANDLE;
  }
  cache_changes_.fetch_add(1, std::memory_order_relaxed);
  MANTRA_DEBUG("pipeline: {} attributes, {} color, depth {}, topology {}{}", key.attribute_count, key.color_count, key.depth_format, key.topology,
               key.rect_list ? " (rect list)" : "");
  return pipeline;
}

}  // namespace mantra
