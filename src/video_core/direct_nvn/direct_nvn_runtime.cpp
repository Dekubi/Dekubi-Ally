// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/direct_nvn/direct_nvn_runtime.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <utility>
#include <boost/container/small_vector.hpp>

#include "common/alignment.h"
#include "common/cityhash.h"
#include "common/div_ceil.h"
#include "common/logging.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/thread.h"
#include "video_core/direct_nvn/shader_translator.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/textures/astc.h"
#include "video_core/textures/bcn.h"
#include "video_core/textures/decoders.h"

namespace VideoCore::DirectNvn {

namespace {

/// Guest memory with the control sections as they were when the program was set.
class SavedControls final : public GuestMemoryView {
public:
    SavedControls(GuestMemoryView& memory, std::span<const ShaderDataGuest> stages,
                  std::span<const std::array<u8, kNvnGlslcControlSize>> controls)
        : m_memory{memory}, m_stages{stages}, m_controls{controls} {}

    bool ReadBytes(u64 vaddr, void* dst, std::size_t size) const override {
        for (std::size_t i = 0; i < m_stages.size(); ++i) {
            const u64 offset = vaddr - m_stages[i].control_vaddr; // wraps when before it
            if (offset < kNvnGlslcControlSize && size <= kNvnGlslcControlSize - offset) {
                std::memcpy(dst, m_controls[i].data() + offset, size);
                return true;
            }
        }
        return m_memory.ReadBytes(vaddr, dst, size);
    }
    bool WriteBytes(u64 vaddr, const void* src, std::size_t size) override {
        return m_memory.WriteBytes(vaddr, src, size);
    }

private:
    GuestMemoryView& m_memory;
    std::span<const ShaderDataGuest> m_stages;
    std::span<const std::array<u8, kNvnGlslcControlSize>> m_controls;
};

constexpr u64 kPoolChunk = 64ULL << 10;

/// Calls func(begin, end) for each part of a range that is not in the set.
template <typename Func>
void ForEachMissing(const boost::icl::interval_set<u64>& set, u64 begin, u64 end, Func&& func) {
    for (auto it = set.lower_bound(boost::icl::interval<u64>::right_open(begin, end));
         it != set.end() && it->lower() < end; ++it) {
        if (begin < it->lower()) {
            func(begin, it->lower());
        }
        begin = (std::max)(begin, it->upper());
    }
    if (begin < end) {
        func(begin, end);
    }
}
/// Bytes that go to the GPU with the next submission.
constexpr u64 kNextTick = (std::numeric_limits<u64>::max)();
using SentRange = boost::icl::interval<u64>;

/// Games must flush what they write to a CPU cached pool. Ocarina of Time does, but small constants
/// can be used just before their flush, so ranges up to this size are still compared, as is
/// everything a copy or clear is about to write.
constexpr u64 kMaxUnflushedCompare = 64ULL << 10;

bool IsIntegerFormat(Format format) {
    switch (format) {
    case Format::R8UI:
    case Format::R8I:
    case Format::R16UI:
    case Format::R16I:
    case Format::R32UI:
    case Format::R32I:
    case Format::RG8UI:
    case Format::RG8I:
    case Format::RG16UI:
    case Format::RG16I:
    case Format::RG32UI:
    case Format::RG32I:
    case Format::RGBA8UI:
    case Format::RGBA8I:
    case Format::RGBA16UI:
    case Format::RGBA16I:
    case Format::RGBA32UI:
    case Format::RGBA32I:
    case Format::RGB10A2UI:
        return true;
    default:
        return false;
    }
}

Shader::AttributeType ToAttributeType(Format format) {
    switch (format) {
    case Format::R8I:
    case Format::R16I:
    case Format::R32I:
    case Format::RG8I:
    case Format::RG16I:
    case Format::RG32I:
    case Format::RGBA8I:
    case Format::RGBA16I:
    case Format::RGBA32I:
        return Shader::AttributeType::SignedInt;
    default:
        return IsIntegerFormat(format) ? Shader::AttributeType::UnsignedInt
                                       : Shader::AttributeType::Float;
    }
}

/// Switch 2 device info values by pname, read from nvnDeviceGetInteger in the sdk module of a dumped
/// retail game. A game that does not get API 231.40 or newer never creates its graphics system. -1:
/// the module asks the GPU driver, value not known here.
constexpr std::array<s32, 179> kSwitch2DeviceInfo{{
    231, 40, 14, 65536, 256, 8, 32, 4, 16, 32, // 0
    16, 4, 4, 4, 32, 32, 32, 256, 256, 4, // 10
    8, 512, 256, 2, 256, 4096, 16384, 16, 1024, 1024, // 20
    64, 1024, 0x7FFFFFFF, 65535, 65535, 8, 1048576, 4096, 16, 4096, // 30
    1, 1, 1, -1, 16, -1, 201, 201, 20, 0, // 40
    1, 8, 8, 4, 32, -1, 4096, 128, -1, 1, // 50
    4, -1, 32, -1, -1, -1, 1, 1, 1, 1, // 60
    5, 1, 1, 1, 1, 1, 1, 16, 2048, 32, // 70
    4096, 65536, 65536, 256, 16384, 262144, 4096, 1, 4, 2, // 80
    0, 4096, 16384, 4096, 128, 32, 65535, 1, -1, 256, // 90
    16, 65535, 65535, 256, 1, 16, 16, 16, 1, 1, // 100
    1, 256, 0, 16, 8, 16, 32, 31, 536870912, 16777216, // 110
    16777216, 1073741824, 32, 1, 64, -1, 1, 0x7FFFFFFF, 32, 32, // 120
    0x3FFFFF, 512, 256, 32, 16383, -1, 8, 0, 0, 4, // 130
    256, 16, 0, 1, 31, 0, 64, 1, 58368, 24576, // 140
    0, 256, 262144, -1, -1, 0, 201, 14, 201, 20, // 150
    163840, 8, 4, 256, 256, 4, 65536, 201, 5, 1, // 160
    0, 63, 1, 0, 1, 0, 4096, 32768, 32, // 170
}};

constexpr u64 kGpuVaAlignment = 65536ULL;

/// Array layers (cube faces included) of a texture with the given NVN target and size.
/// Block linear levels, one after the other. OoT's own files are in this layout.
struct TiledLayout {
    struct Level {
        u64 offset, size;
        u32 width, height, depth, blocks_x, blocks_y, block_height_log2, block_depth_log2;
    };
    std::vector<Level> levels;
    u64 layer_size = 0;
};

TiledLayout GetTiledLayout(u32 block_width, u32 block_height, u32 block_bytes, u32 width, u32 height,
                           u32 depth, u32 levels, bool layered,
                           std::optional<u32> given_block_height_log2 = std::nullopt) {
    // A block holds up to 16 GOBs of 64 bytes by 8 rows, slices first.
    const auto log2_ceil = [](u32 value) { return static_cast<u32>(std::bit_width(value - 1)); };
    const u32 first_depth_log2 = std::min(log2_ceil(depth), 5U);
    const u32 first_height_log2 = given_block_height_log2.value_or(
        std::min(log2_ceil(Common::DivCeil(Common::DivCeil(height, block_height), 8U)),
                 4U - std::min(first_depth_log2, 4U)));
    TiledLayout layout;
    for (u32 i = 0; i < levels; ++i) {
        TiledLayout::Level level{};
        level.offset = layout.layer_size;
        level.width = std::max(1U, width >> i);
        level.height = std::max(1U, height >> i);
        level.depth = std::max(1U, depth >> i);
        level.blocks_x = Common::DivCeil(level.width, block_width);
        level.blocks_y = Common::DivCeil(level.height, block_height);
        // A level's block shrinks while half of it still holds every row or slice.
        level.block_height_log2 =
            std::min(first_height_log2, log2_ceil(Common::DivCeil(level.blocks_y, 8U)));
        level.block_depth_log2 = std::min(first_depth_log2, log2_ceil(level.depth));
        level.size = Common::AlignUp(u64{level.blocks_x} * block_bytes, 64) *
                     Common::AlignUp(u64{level.blocks_y}, 8ULL << level.block_height_log2) *
                     Common::AlignUp(u64{level.depth}, 1ULL << level.block_depth_log2);
        layout.layer_size += level.size;
        layout.levels.push_back(level);
    }
    if (layered) {
        layout.layer_size =
            Common::AlignUp(layout.layer_size, 512ULL << layout.levels[0].block_height_log2);
    }
    return layout;
}

u32 TextureLayers(TextureTarget target, u32 height, u32 depth) noexcept {
    switch (target) {
    case TextureTarget::Target1DArray:
        return std::max(1U, height);
    case TextureTarget::Target2DArray:
    case TextureTarget::Target2DMultisampleArray:
        return std::max(1U, depth);
    case TextureTarget::TargetCubemap:
        return 6;
    case TextureTarget::TargetCubemapArray:
        return depth % 6 == 0 && depth != 0 ? depth : std::max(1U, depth) * 6;
    default:
        return 1;
    }
}

VkImageViewType ToVkViewType(TextureTarget target) noexcept {
    switch (target) {
    case TextureTarget::Target1D:
        return VK_IMAGE_VIEW_TYPE_1D;
    case TextureTarget::Target1DArray:
        return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    case TextureTarget::Target3D:
        return VK_IMAGE_VIEW_TYPE_3D;
    case TextureTarget::Target2DArray:
    case TextureTarget::Target2DMultisampleArray:
        return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TextureTarget::TargetCubemap:
        return VK_IMAGE_VIEW_TYPE_CUBE;
    case TextureTarget::TargetCubemapArray:
        return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    default:
        return VK_IMAGE_VIEW_TYPE_2D;
    }
}

/// The view type for a shader that declares `wanted`, where the image of a `bound` view allows it.
VkImageViewType ShaderViewType(VkImageViewType bound, Shader::TextureType wanted) noexcept {
    const bool is_cube =
        bound == VK_IMAGE_VIEW_TYPE_CUBE || bound == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    if (!is_cube && bound != VK_IMAGE_VIEW_TYPE_2D && bound != VK_IMAGE_VIEW_TYPE_2D_ARRAY) {
        return bound;
    }
    switch (wanted) {
    case Shader::TextureType::Color2D:
    case Shader::TextureType::Color2DRect:
        return VK_IMAGE_VIEW_TYPE_2D;
    case Shader::TextureType::ColorArray2D:
        return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case Shader::TextureType::ColorCube:
        return is_cube ? VK_IMAGE_VIEW_TYPE_CUBE : bound;
    case Shader::TextureType::ColorArrayCube:
        return is_cube ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : bound;
    default:
        return bound;
    }
}

bool GetAstcBlockDimensions(Format fmt, u32& out_bw, u32& out_bh) noexcept {
    const u32 raw = static_cast<u32>(fmt);
    u32 idx = 0;
    if (raw >= 121U && raw <= 134U) {
        idx = raw - 121U;
    } else if (raw >= 135U && raw <= 148U) { // sRGB
        idx = raw - 135U;
    } else {
        return false;
    }
    static constexpr std::array<std::pair<u32, u32>, 14> kAstcDims{{
        {4, 4},   {5, 4},   {5, 5},  {6, 5},  {6, 6},  {8, 5},  {8, 6},
        {8, 8},   {10, 5},  {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12},
    }};
    out_bw = kAstcDims[idx].first;
    out_bh = kAstcDims[idx].second;
    return true;
}

bool IsAstc(Format fmt) noexcept {
    u32 width = 0;
    u32 height = 0;
    return GetAstcBlockDimensions(fmt, width, height);
}

// ASTC texels are kept as BC3, a quarter of the size of RGBA8, or as RGBA8.
bool IsBc3(VkFormat format) noexcept {
    return format == VK_FORMAT_BC3_UNORM_BLOCK || format == VK_FORMAT_BC3_SRGB_BLOCK;
}

VkFormat AstcToBc3(VkFormat rgba8) noexcept {
    return rgba8 == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
}

u64 DecodedAstcSize(u32 width, u32 height, u32 depth, bool bc3) noexcept {
    return bc3 ? u64{Common::DivCeil(width, 4U)} * Common::DivCeil(height, 4U) * depth * 16
               : u64{width} * height * depth * 4;
}

void DecodeAstc(std::span<const u8> astc, u32 width, u32 height, u32 depth, u32 block_width,
                u32 block_height, bool bc3, std::span<u8> out) {
    if (!bc3) {
        Tegra::Texture::ASTC::Decompress(astc, width, height, depth, block_width, block_height, out);
        return;
    }
    std::vector<u8> rgba(DecodedAstcSize(width, height, depth, false));
    Tegra::Texture::ASTC::Decompress(astc, width, height, depth, block_width, block_height, rgba);
    Tegra::Texture::BCN::CompressBC3(rgba, width, height, depth, out);
}

// Whether a region of a level can be written on its own when texels are stored in 4x4 blocks.
bool CoversBc3Blocks(u32 x, u32 y, u32 width, u32 height, u32 level_width, u32 level_height) noexcept {
    return x % 4 == 0 && y % 4 == 0 && ((x + width) % 4 == 0 || x + width == level_width) &&
           ((y + height) % 4 == 0 || y + height == level_height);
}

template <typename T>
u32 AllocateSlot(std::vector<T>& table, std::atomic<u32>& next_gen) {
    for (std::size_t i = 0; i < table.size(); ++i) {
        if (!table[i].alive) {
            table[i] = T{};
            table[i].alive = true;
            table[i].generation = next_gen++;
            return static_cast<u32>(i + 1);
        }
    }
    T entry{};
    entry.alive = true;
    entry.generation = next_gen++;
    table.push_back(std::move(entry));
    return static_cast<u32>(table.size());
}

/// Pipelines are built on the guest's submitting thread, so a slow one freezes the game.
void LogSlowPipeline(std::string_view kind, u64 hash,
                     std::chrono::steady_clock::time_point start) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    if (ms >= 500) {
        LOG_WARNING(Render_Vulkan, "DirectNVN: {} pipeline {:016x} took {} ms to build", kind, hash,
                    ms);
    }
}

} // namespace

DirectNvnRuntime::DirectNvnRuntime(const Vulkan::Device& device,
                                   Vulkan::MemoryAllocator& memory_allocator,
                                   std::mutex* submit_mutex)
    : m_device{device}, m_memory_allocator{memory_allocator},
      m_external_submit_mutex{submit_mutex} {
    const auto& logical = m_device.GetLogical();

    m_command_pool = logical.CreateCommandPool({
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
                 VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = m_device.GetGraphicsFamily(),
    });

    m_descriptor_pool = CreateDescriptorPoolChunk();

    m_pipeline_cache = logical.CreatePipelineCache({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .initialDataSize = 0,
        .pInitialData = nullptr,
    });

    InitSharedLayouts();
}

DirectNvnRuntime::~DirectNvnRuntime() {
    m_replay_thread = {}; // stops and joins it
    std::scoped_lock lock{m_mutex};
    for (auto& q : m_queues) {
        if (q.alive) {
            WaitQueueTick(q, q.last_submitted_tick);
        }
    }
    m_device.GetLogical().WaitIdle();
    ReclaimDeferredResources(~u64{0});
}

void DirectNvnRuntime::StartReplayThread(std::unique_ptr<GuestMemoryView> memory) {
    m_replay_memory = std::move(memory);
    m_replay_thread = std::jthread([this](std::stop_token stop) { ReplayLoop(stop); });
}

void DirectNvnRuntime::ReplayLoop(std::stop_token stop) {
    Common::SetCurrentThreadName("DirectNvnReplay");
    std::unique_lock lock{m_work_mutex};
    while (m_work_changed.wait(lock, stop, [this] {
        return m_replay_owner == std::thread::id{} && !m_held_work.empty() &&
               !FrontWaitsForCpu(*m_replay_memory);
    })) {
        m_replay_owner = std::this_thread::get_id();
        lock.unlock();
        // One failed submission must not end the thread: the game waits for the work behind it.
        try {
            std::scoped_lock runtime_lock{m_mutex};
            RunHeldWork(false, *m_replay_memory);
        } catch (const std::exception& ex) {
            LOG_CRITICAL(Render_Vulkan, "DirectNVN: replay failed: {}", ex.what());
        }
        lock.lock();
        m_replay_owner = {};
        m_work_changed.notify_all();
    }
}

DirectNvnRuntime::ReplayOwner::ReplayOwner(DirectNvnRuntime& runtime, const GuestMemoryView& mem)
    : m_runtime{runtime}, m_lock{runtime.m_mutex, std::defer_lock} {
    if (runtime.m_replay_thread.joinable()) {
        std::unique_lock lock{runtime.m_work_mutex};
        if (runtime.m_replay_owner != std::this_thread::get_id()) {
            runtime.m_work_changed.wait(lock, [&] { return runtime.IsReplayIdle(mem); });
            runtime.m_replay_owner = std::this_thread::get_id();
            m_owns = true;
        }
    }
    m_lock.lock();
    runtime.ApplyTextureChanges();
}

DirectNvnRuntime::ReplayOwner::~ReplayOwner() {
    m_lock.unlock();
    if (m_owns) {
        std::scoped_lock lock{m_runtime.m_work_mutex};
        m_runtime.m_replay_owner = {};
        m_runtime.m_work_changed.notify_all();
    }
}

DirectNvnRuntime::OwnedCommandBuffer DirectNvnRuntime::AllocateCommandBuffer() {
    return {m_command_pool.Allocate(1)[0],
            {*m_device.GetLogical(), *m_command_pool, &m_device.GetDispatchLoader()}};
}

vk::DescriptorPool DirectNvnRuntime::CreateDescriptorPoolChunk() {
    const std::array<VkDescriptorPoolSize, 4> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096},
    }};
    return m_device.GetLogical().CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .maxSets = 4096,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    });
}

vk::DescriptorSets DirectNvnRuntime::AllocateDescriptorSet(VkDescriptorSetLayout dsl) {
    const VkDescriptorSetLayout layout = (dsl != VK_NULL_HANDLE) ? dsl : *m_descriptor_set_layout;
    VkDescriptorSetAllocateInfo alloc_info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .pNext = nullptr,
        .descriptorPool = *m_descriptor_pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &layout,
    };
    try {
        // An exhausted pool is reported by the returned sets, a fragmented one may throw.
        auto sets = m_descriptor_pool.Allocate(alloc_info);
        if (!sets.IsOutOfPoolMemory()) {
            return sets;
        }
    } catch (const Vulkan::vk::Exception&) {
    }
    // Sets are only given back with their pool.
    DeferredResource full{};
    // The submission being recorded still uses it, and is not in flight yet.
    full.retired_tick = m_global_submitted_tick + 1;
    full.descriptor_pool = std::exchange(m_descriptor_pool, CreateDescriptorPoolChunk());
    m_deferred_destruction.push_back(std::move(full));
    alloc_info.descriptorPool = *m_descriptor_pool;
    return m_descriptor_pool.Allocate(alloc_info);
}

void DirectNvnRuntime::SetPresentCallback(PresentCallback callback) {
    std::scoped_lock lock{m_mutex};
    m_present_callback = std::move(callback);
}

void DirectNvnRuntime::SetQueueSubmitMutex(std::mutex* submit_mutex) noexcept {
    std::scoped_lock lock{m_mutex};
    m_external_submit_mutex = submit_mutex;
}

void DirectNvnRuntime::SubmitGraphicsQueue(const VkSubmitInfo& submit_info, VkFence fence) {
    if (m_external_submit_mutex != nullptr) {
        std::scoped_lock qlock{*m_external_submit_mutex};
        m_device.GetGraphicsQueue().Submit(submit_info, fence);
    } else {
        m_device.GetGraphicsQueue().Submit(submit_info, fence);
    }
}

void DirectNvnRuntime::RebuildProgramReflectedLayouts(ProgramEntry& prog, u64 retired_tick) {
    if (prog.reflected_pipeline_layout) {
        DeferredResource def{};
        def.retired_tick = retired_tick;
        def.pipeline_layout = std::move(prog.reflected_pipeline_layout);
        m_deferred_destruction.push_back(std::move(def));
    }
    if (prog.reflected_dsl) {
        DeferredResource def{};
        def.retired_tick = retired_tick;
        def.descriptor_set_layout = std::move(prog.reflected_dsl);
        m_deferred_destruction.push_back(std::move(def));
    }
    if (prog.reflected_bindings.empty()) {
        return;
    }

    std::vector<VkDescriptorSetLayoutBinding> vk_bindings;
    vk_bindings.reserve(prog.reflected_bindings.size());
    std::unordered_map<u32, std::size_t> binding_index;
    for (const auto& rb : prog.reflected_bindings) {
        VkDescriptorType dtype = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        if (rb.kind == ReflectedBindingKind::StorageBuffer) {
            dtype = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        } else if (rb.kind == ReflectedBindingKind::CombinedImageSampler) {
            dtype = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        } else if (rb.kind == ReflectedBindingKind::StorageImage) {
            dtype = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        }
        if (const auto it = binding_index.find(rb.vk_binding); it != binding_index.end()) {
            // Avoid duplicate VkDescriptorSetLayoutBinding::binding (VUID-00279).
            continue;
        }
        binding_index.emplace(rb.vk_binding, vk_bindings.size());
        vk_bindings.push_back({
            .binding = rb.vk_binding,
            .descriptorType = dtype,
            .descriptorCount = std::max(1U, rb.descriptor_count),
            .stageFlags = VK_SHADER_STAGE_ALL,
            .pImmutableSamplers = nullptr,
        });
    }

    const auto& logical = m_device.GetLogical();
    prog.reflected_dsl = logical.CreateDescriptorSetLayout({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .bindingCount = static_cast<u32>(vk_bindings.size()),
        .pBindings = vk_bindings.data(),
    });
    const VkDescriptorSetLayout raw_dsl = *prog.reflected_dsl;
    prog.reflected_pipeline_layout = logical.CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 1,
        .pSetLayouts = &raw_dsl,
        .pushConstantRangeCount = 0,
        .pPushConstantRanges = nullptr,
    });
}

void DirectNvnRuntime::InitSharedLayouts() {
    const auto& logical = m_device.GetLogical();

    const std::array<VkDescriptorSetLayoutBinding, 3> bindings{{
        {
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        },
        {
            .binding = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        },
        {
            .binding = 2,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        },
    }};

    m_descriptor_set_layout = logical.CreateDescriptorSetLayout({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    });

    const VkDescriptorSetLayout dsl = *m_descriptor_set_layout;
    m_pipeline_layout = logical.CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 1,
        .pSetLayouts = &dsl,
        .pushConstantRangeCount = 0,
        .pPushConstantRanges = nullptr,
    });

    // Dummy UBO/SSBO + 1x1 dummy texture/sampler for unbound descriptor slots.
    m_dummy_ubo = m_memory_allocator.CreateBuffer(
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = 256,
            .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        },
        Vulkan::MemoryUsage::Upload);
    if (auto span = m_dummy_ubo.Mapped(); !span.empty()) {
        std::memset(span.data(), 0, span.size());
        m_dummy_ubo.Flush();
    }

    m_dummy_image = m_memory_allocator.CreateImage({
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = {1, 1, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });
    m_dummy_image_view = logical.CreateImageView({
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *m_dummy_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .components = {},
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    });
    m_dummy_sampler = logical.CreateSampler({
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0f,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0f,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_ALWAYS,
        .minLod = 0.0f,
        .maxLod = 0.0f,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    });

    // Transition dummy image to SHADER_READ_ONLY_OPTIMAL once.
    auto cmd_alloc = AllocateCommandBuffer();
    vk::CommandBuffer cmd(cmd_alloc.get(), m_device.GetDispatchLoader());
    cmd.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });
    const VkImageMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = *m_dummy_image,
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                        barrier);
    cmd.End();
    auto fence = logical.CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc.get();
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 0,
        .pWaitSemaphores = nullptr,
        .pWaitDstStageMask = nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &raw_cmd,
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    SubmitGraphicsQueue(submit_info, *fence);
    fence.Wait();
}

// --- Validation Helpers ---

bool DirectNvnRuntime::WriteHeader(u64 vaddr, u32 magic, u32 id, u32 generation,
                                   GuestMemoryView& mem) {
    const OpaqueObjectHeader hdr{magic, generation, id, 0};
    return mem.Write(vaddr, hdr);
}

std::optional<OpaqueObjectHeader> DirectNvnRuntime::ReadAndVerifyHeader(
    u64 vaddr, u32 expected_magic, const GuestMemoryView& mem) const {
    if (vaddr == 0) {
        return std::nullopt;
    }
    OpaqueObjectHeader hdr{};
    if (!mem.Read(vaddr, hdr) || hdr.magic != expected_magic || hdr.id == 0) {
        return std::nullopt;
    }
    return hdr;
}

void DirectNvnRuntime::ClearHeader(u64 vaddr, GuestMemoryView& mem) {
    const OpaqueObjectHeader dead{Magic::Finalized, 0, 0, 0};
    mem.Write(vaddr, dead);
}

// --- Device ---

bool DirectNvnRuntime::DeviceInitialize(u64 device_vaddr, const DeviceBuilderPod& builder,
                                        GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const u32 id = AllocateSlot(m_devices, m_next_generation);
    auto& entry = m_devices[id - 1];
    entry.flags = builder.flags;
    return WriteHeader(device_vaddr, Magic::Device, id, entry.generation, mem);
}

void DirectNvnRuntime::DeviceFinalize(u64 device_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(device_vaddr, Magic::Device, mem);
    if (!hdr || hdr->id > m_devices.size()) {
        return;
    }
    auto& entry = m_devices[hdr->id - 1];
    if (entry.alive && entry.generation == hdr->generation) {
        entry.alive = false;
        ClearHeader(device_vaddr, mem);
    }
}

bool DirectNvnRuntime::DeviceGetInteger(u64 device_vaddr, u32 pname, s32& out_value,
                                        const GuestMemoryView& mem) {
    // NVN allows querying static device info with device == NULL on Switch 1 & Switch 2.
    if (device_vaddr != 0) {
        const auto hdr = ReadAndVerifyHeader(device_vaddr, Magic::Device, mem);
        if (!hdr || hdr->id > m_devices.size() || !m_devices[hdr->id - 1].alive ||
            m_devices[hdr->id - 1].generation != hdr->generation) {
            return false;
        }
    }
    if (Settings::CurrentProgramIsSwitch2() && pname < kSwitch2DeviceInfo.size() &&
        kSwitch2DeviceInfo[pname] >= 0) {
        out_value = kSwitch2DeviceInfo[pname];
        return true;
    }
    switch (pname) {
    case 0: // API_MAJOR_VERSION
        out_value = 55;
        return true;
    case 1: // API_MINOR_VERSION
        out_value = 100;
        return true;
    case 2: // UNIFORM_BUFFER_BINDINGS_PER_STAGE
        out_value = 14;
        return true;
    case 3: // MAX_UNIFORM_BUFFER_SIZE
        out_value = 65536;
        return true;
    case 4: // UNIFORM_BUFFER_ALIGNMENT
        out_value = static_cast<s32>(std::max<u64>(256, m_device.GetUniformBufferAlignment()));
        return true;
    case 5: // COLOR_BUFFER_BINDINGS
        out_value = 8;
        return true;
    case 6: // VERTEX_BUFFER_BINDINGS
        out_value = 16;
        return true;
    case 7: // TRANSFORM_FEEDBACK_BUFFER_BINDINGS
        out_value = 4;
        return true;
    case 8: // SHADER_STORAGE_BUFFER_BINDINGS_PER_STAGE
        out_value = 16;
        return true;
    case 9: // TEXTURE_BINDINGS_PER_STAGE
        out_value = 32;
        return true;
    case 10: // COUNTER_ALIGNMENT
        out_value = 16;
        return true;
    case 11: // TRANSFORM_FEEDBACK_BUFFER_ALIGNMENT
    case 12: // TRANSFORM_FEEDBACK_CONTROL_ALIGNMENT
    case 13: // INDIRECT_DRAW_ALIGNMENT
        out_value = 4;
        return true;
    case 14: // VERTEX_ATTRIBUTES
        out_value = 16;
        return true;
    case 15: // TEXTURE_DESCRIPTOR_SIZE
    case 16: // SAMPLER_DESCRIPTOR_SIZE
        out_value = 32;
        return true;
    case 17: // RESERVED_TEXTURE_DESCRIPTORS
    case 18: // RESERVED_SAMPLER_DESCRIPTORS
        out_value = 256;
        return true;
    case 19: // COMMAND_BUFFER_COMMAND_ALIGNMENT
        out_value = 4;
        return true;
    case 20: // COMMAND_BUFFER_CONTROL_ALIGNMENT
        out_value = 8;
        return true;
    case 21: // COMMAND_BUFFER_MIN_COMMAND_SIZE
    case 22: // COMMAND_BUFFER_MIN_CONTROL_SIZE
        out_value = 512;
        return true;
    case 23: // SHADER_SCRATCH_MEMORY_SCALE_FACTOR_MINIMUM
        out_value = 2;
        return true;
    case 24: // SHADER_SCRATCH_MEMORY_SCALE_FACTOR_RECOMMENDED
        out_value = 256;
        return true;
    case 25: // SHADER_SCRATCH_MEMORY_ALIGNMENT
        out_value = 4096;
        return true;
    case 26: // SHADER_SCRATCH_MEMORY_GRANULARITY
        out_value = 131072;
        return true;
    case 27: // MAX_TEXTURE_ANISOTROPY
        out_value = 16;
        return true;
    case 28: // MAX_COMPUTE_WORK_GROUP_SIZE_X
    case 29: // MAX_COMPUTE_WORK_GROUP_SIZE_Y
    case 31: // MAX_COMPUTE_WORK_GROUP_SIZE_TOTAL
        out_value = 1024;
        return true;
    case 30: // MAX_COMPUTE_WORK_GROUP_SIZE_Z
        out_value = 64;
        return true;
    case 32: // MAX_COMPUTE_WORK_GROUP_COUNT_X
    case 33: // MAX_COMPUTE_WORK_GROUP_COUNT_Y
    case 34: // MAX_COMPUTE_WORK_GROUP_COUNT_Z
    case 35: // MAX_COMPUTE_DISPATCH_INDIRECT_ELEMENTS
        out_value = 65535;
        return true;
    case 36: // MAX_TEXTURE_POOL_SIZE
        out_value = 65536;
        return true;
    case 37: // MAX_SAMPLER_POOL_SIZE
        out_value = 4096;
        return true;
    case 38: // MAX_VIEWPORTS
        out_value = 16;
        return true;
    case 39: // MEMPOOL_TEXTURE_OBJECT_PAGE_ALIGNMENT
    case 56: // MEMORY_POOL_MEMORY_ALIGNMENT
        out_value = 4096;
        return true;
    case 57: // LINEAR_TEXTURE_STRIDE_ALIGNMENT
        out_value = 32;
        return true;
    case 62: // MAX_PATCH_SIZE
        out_value = 32;
        return true;
    case 81: // QUEUE_COMMAND_MEMORY_MIN_SIZE
        out_value = 65536;
        return true;
    case 85: // QUEUE_CONTROL_MEMORY_MIN_SIZE
    case 91: // QUEUE_COMMAND_MEMORY_MIN_FLUSH_THRESHOLD
        out_value = 4096;
        return true;
    case 94: // SUPPORTS_MIN_MAX_FILTERING
        out_value = 1;
        return true;
    default:
        out_value = 256;
        LOG_WARNING(Render_Vulkan, "DirectNVN: DeviceGetInteger unknown pname={}", pname);
        return true;
    }
}

void DirectNvnRuntime::DeviceSetWindowOriginMode(u64 device_vaddr, u32 mode,
                                                 const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(device_vaddr, Magic::Device, mem);
    if (!hdr || hdr->id > m_devices.size()) {
        return;
    }
    auto& dev = m_devices[hdr->id - 1];
    if (dev.alive && dev.generation == hdr->generation) {
        dev.window_origin_mode = static_cast<WindowOriginMode>(mode);
    }
}

void DirectNvnRuntime::DeviceSetDepthMode(u64 device_vaddr, u32 mode, const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(device_vaddr, Magic::Device, mem);
    if (!hdr || hdr->id > m_devices.size()) {
        return;
    }
    auto& dev = m_devices[hdr->id - 1];
    if (dev.alive && dev.generation == hdr->generation) {
        dev.depth_mode = static_cast<DepthMode>(mode);
    }
}

NvnTextureHandle DirectNvnRuntime::DeviceGetTextureHandle(u64 device_vaddr, s32 texture_id,
                                                          s32 sampler_id,
                                                          const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(device_vaddr, Magic::Device, mem);
    if (!hdr || hdr->id > m_devices.size() || !m_devices[hdr->id - 1].alive ||
        m_devices[hdr->id - 1].generation != hdr->generation) {
        return 0;
    }
    if (texture_id < 0 || sampler_id < 0) {
        return 0;
    }
    // Standard Switch NVN bindless handle packing: bits 0..19 = texture slot, bits 20..31 = sampler slot.
    return (static_cast<u64>(texture_id) & 0xFFFFFULL) |
           ((static_cast<u64>(sampler_id) & 0xFFFULL) << 20);
}

// --- Queue & Sync ---

bool DirectNvnRuntime::QueueInitialize(u64 queue_vaddr, const QueueBuilderPod& builder,
                                       GuestMemoryView& mem) {
    const auto device = ReadAndVerifyHeader(builder.device_vaddr, Magic::Device, mem);
    if (builder.device_vaddr != 0 && !device) {
        return false;
    }
    std::scoped_lock lock{m_flight_mutex};
    const u32 id = AllocateSlot(m_queues, m_next_generation);
    auto& entry = m_queues[id - 1];
    entry.device_id = device ? device->id : 0;
    entry.last_submitted_tick = 0;
    entry.completed_tick = 0;
    return WriteHeader(queue_vaddr, Magic::Queue, id, entry.generation, mem);
}

void DirectNvnRuntime::QueueFinalize(u64 queue_vaddr, GuestMemoryView& mem) {
    RunHeldWork(true, mem);
    const auto hdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    if (!hdr || hdr->id > m_queues.size()) {
        return;
    }
    auto& q = m_queues[hdr->id - 1];
    if (q.alive && q.generation == hdr->generation) {
        WaitQueueTick(q, q.last_submitted_tick);
        std::scoped_lock lock{m_flight_mutex};
        q.alive = false;
        ClearHeader(queue_vaddr, mem);
    }
}

u64 DirectNvnRuntime::SafeCompletedTick() const noexcept {
    std::scoped_lock lock{m_flight_mutex};
    u64 safe = m_recording_tick != 0 ? m_recording_tick - 1 : m_global_submitted_tick;
    for (const auto& q : m_queues) {
        if (!q.alive) {
            continue;
        }
        for (const auto& batch : q.in_flight) {
            if (batch.tick > 0 && !batch.done) {
                safe = std::min(safe, batch.tick - 1);
            }
        }
    }
    return safe;
}

u64 DirectNvnRuntime::BeginTick() {
    std::scoped_lock lock{m_flight_mutex};
    return m_recording_tick = ++m_global_submitted_tick;
}

void DirectNvnRuntime::AddInFlight(QueueEntry& queue, SubmittedBatch batch) {
    std::scoped_lock lock{m_flight_mutex};
    queue.last_submitted_tick = batch.tick;
    queue.in_flight.push_back(std::move(batch));
    m_recording_tick = 0;
}

void DirectNvnRuntime::AbandonTick() noexcept {
    std::scoped_lock lock{m_flight_mutex};
    m_recording_tick = 0;
}

void DirectNvnRuntime::NoteCompletions() {
    std::scoped_lock lock{m_flight_mutex};
    for (auto& queue : m_queues) {
        for (auto& batch : queue.in_flight) {
            if (!batch.done && batch.fence->GetStatus() == VK_SUCCESS) {
                batch.done = true;
                queue.completed_tick = std::max(queue.completed_tick, batch.tick);
            }
        }
    }
}

void DirectNvnRuntime::PollQueueCompletions(QueueEntry& queue) {
    std::scoped_lock runtime_lock{m_mutex}; // an invalidate may use the command pool
    NoteCompletions();
    {
        std::scoped_lock lock{m_flight_mutex};
        std::erase_if(queue.in_flight, [](const SubmittedBatch& batch) { return batch.done; });
    }
    ReclaimDeferredResources(SafeCompletedTick());
}

bool DirectNvnRuntime::WaitForTick(u32 queue_id, u64 target_tick, u64 timeout_ns) {
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        std::shared_ptr<vk::Fence> fence;
        {
            std::scoped_lock lock{m_flight_mutex};
            auto& in_flight = m_queues[queue_id - 1].in_flight;
            const auto it = std::ranges::find_if(in_flight, [&](const SubmittedBatch& batch) {
                return !batch.done && batch.tick <= target_tick;
            });
            if (it == in_flight.end()) {
                return true;
            }
            fence = it->fence;
        }
        u64 left = timeout_ns;
        if (timeout_ns != (std::numeric_limits<u64>::max)()) {
            const auto spent = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                    std::chrono::steady_clock::now() - start)
                                                    .count());
            left = timeout_ns - std::min(timeout_ns, spent);
        }
        if (fence->Wait(left) == VK_TIMEOUT) {
            return false;
        }
        std::scoped_lock lock{m_flight_mutex};
        auto& queue = m_queues[queue_id - 1];
        for (auto& batch : queue.in_flight) {
            if (batch.fence == fence) {
                batch.done = true;
                queue.completed_tick = std::max(queue.completed_tick, batch.tick);
            }
        }
    }
}

void DirectNvnRuntime::WaitQueueTick(QueueEntry& queue, u64 target_tick) {
    if (target_tick != 0) {
        WaitForTick(static_cast<u32>(&queue - m_queues.data()) + 1, target_tick,
                    (std::numeric_limits<u64>::max)());
        PollQueueCompletions(queue);
    }
}

void DirectNvnRuntime::ReclaimDeferredResources(u64 completed_tick) {
    std::erase_if(m_deferred_destruction, [completed_tick](const DeferredResource& resource) {
        return resource.retired_tick <= completed_tick;
    });
}

void DirectNvnRuntime::QueueFlush(u64 queue_vaddr, const GuestMemoryView& mem) {
    if (m_replay_thread.joinable()) {
        return; // each submission polls
    }
    const ReplayOwner owner{*this, mem};
    const auto hdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    if (!hdr || hdr->id > m_queues.size()) {
        return;
    }
    auto& q = m_queues[hdr->id - 1];
    if (!q.alive || q.generation != hdr->generation) {
        return;
    }
    PollQueueCompletions(q);
}

void DirectNvnRuntime::QueueFinish(u64 queue_vaddr, GuestMemoryView& mem) {
    const ReplayOwner owner{*this, mem};
    RunHeldWork(true, mem);
    const auto hdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    if (!hdr || hdr->id > m_queues.size()) {
        return;
    }
    auto& q = m_queues[hdr->id - 1];
    if (!q.alive || q.generation != hdr->generation) {
        return;
    }
    WaitQueueTick(q, q.last_submitted_tick);
}

bool DirectNvnRuntime::SyncInitialize(u64 sync_vaddr, u64 device_vaddr, GuestMemoryView& mem) {
    if (device_vaddr != 0 && !ReadAndVerifyHeader(device_vaddr, Magic::Device, mem)) {
        return false;
    }
    std::scoped_lock lock{m_work_mutex};
    const u32 id = AllocateSlot(m_syncs, m_next_generation);
    return WriteHeader(sync_vaddr, Magic::Sync, id, m_syncs[id - 1].generation, mem);
}

void DirectNvnRuntime::SyncFinalize(u64 sync_vaddr, GuestMemoryView& mem) {
    std::scoped_lock lock{m_work_mutex};
    const auto hdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem);
    if (!hdr || hdr->id > m_syncs.size()) {
        return;
    }
    auto& s = m_syncs[hdr->id - 1];
    if (s.alive && s.generation == hdr->generation) {
        std::erase_if(m_held_work,
                      [&](const HeldWork& work) { return work.sync_vaddr == sync_vaddr; });
        s.alive = false;
        ClearHeader(sync_vaddr, mem);
    }
}

void DirectNvnRuntime::QueueFenceSync(u64 queue_vaddr, u64 sync_vaddr, SyncCondition, u32,
                                      GuestMemoryView& mem) {
    if (sync_vaddr != 0) {
        AddWork({.queue_vaddr = queue_vaddr, .sync_vaddr = sync_vaddr}, false, mem);
    }
}

void DirectNvnRuntime::ExecuteFenceSync(u64 queue_vaddr, u64 sync_vaddr,
                                        const GuestMemoryView& mem) {
    const auto qhdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    const auto shdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem);
    if (!qhdr || !shdr || qhdr->id > m_queues.size() || shdr->id > m_syncs.size()) {
        return;
    }
    auto& q = m_queues[qhdr->id - 1];
    auto& s = m_syncs[shdr->id - 1];
    if (!q.alive || q.generation != qhdr->generation || !s.alive ||
        s.generation != shdr->generation) {
        return;
    }
    s.queue_id = qhdr->id;
    s.queue_generation = q.generation;
    s.tick = q.last_submitted_tick;
    s.signaled = true;
}

bool DirectNvnRuntime::QueueWaitSync(u64 queue_vaddr, u64 sync_vaddr, const GuestMemoryView& mem) {
    const auto qhdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    const auto shdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem);
    if (!qhdr || !shdr || qhdr->id > m_queues.size() || shdr->id > m_syncs.size()) {
        return false;
    }
    const auto& q = m_queues[qhdr->id - 1];
    const auto& s = m_syncs[shdr->id - 1];
    if (!q.alive || q.generation != qhdr->generation || !s.alive ||
        s.generation != shdr->generation) {
        return false;
    }
    // Single graphics queue: prior submissions on the same queue are already serialized.
    {
        std::scoped_lock lock{m_work_mutex};
        bool here = !s.signaled || s.queue_id == 0 || s.queue_id == qhdr->id;
        for (const auto& work : m_held_work) {
            if (work.sync_vaddr == sync_vaddr) {
                here = work.queue_vaddr == queue_vaddr; // the last fence counts
            }
        }
        if (here) {
            return true;
        }
    }
    const ReplayOwner owner{*this, mem};
    if (s.signaled && s.queue_id != 0 && s.queue_id != qhdr->id && s.queue_id <= m_queues.size()) {
        auto& other = m_queues[s.queue_id - 1];
        if (other.alive && other.generation == s.queue_generation) {
            WaitQueueTick(other, s.tick);
        }
    }
    return true;
}

SyncWaitResult DirectNvnRuntime::SyncWait(u64 sync_vaddr, u64 timeout_ns, GuestMemoryView& mem) {
    const auto start = std::chrono::steady_clock::now();
    const bool forever = timeout_ns == NVN_WAIT_TIMEOUT_MAXIMUM;
    const auto left = [&] {
        const auto spent = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start);
        return timeout_ns - std::min(timeout_ns, static_cast<u64>(spent.count()));
    };
    std::unique_lock lock{m_work_mutex};
    // Until its fence has run, the sync still holds the result of its last use.
    const auto queued = [&] {
        return std::ranges::any_of(m_held_work, [&](const HeldWork& work) {
            return work.sync_vaddr == sync_vaddr;
        });
    };
    // The sync may be queued more than once: its last fence counts.
    while (queued()) {
        if (timeout_ns == 0) {
            return SyncWaitResult::TimeoutExpired;
        }
        const auto ready = [&] { return !queued() || IsReplayIdle(mem); };
        if (!m_replay_thread.joinable()) {
            // Only a signal is missing, and nothing else would run the work.
        } else if (forever) {
            m_work_changed.wait(lock, ready);
        } else {
            // A day is longer than any wait, and does not overflow the clock.
            constexpr u64 kDay = 86'400'000'000'000ULL;
            if (!m_work_changed.wait_for(lock, std::chrono::nanoseconds{std::min(left(), kDay)},
                                         ready)) {
                return SyncWaitResult::TimeoutExpired;
            }
        }
        if (queued()) {
            // shortcut: the work runs now, before the signal it waits for. Upgrade when a game waits
            // for a fence before it signals the event (see the log).
            lock.unlock();
            {
                const ReplayOwner owner{*this, mem}; // takes m_work_mutex when it goes, too
                lock.lock();
                // Its signal may have come meanwhile, and what is queued now may be later work.
                const bool still_queued = queued();
                lock.unlock();
                if (still_queued) {
                    RunHeldWork(true, mem, sync_vaddr);
                }
            }
            lock.lock();
        }
    }
    const auto shdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem);
    if (!shdr || shdr->id > m_syncs.size()) {
        return SyncWaitResult::Failed;
    }
    const SyncEntry s = m_syncs[shdr->id - 1];
    lock.unlock();
    if (!s.alive || s.generation != shdr->generation || !s.signaled) {
        return SyncWaitResult::Failed;
    }
    {
        std::scoped_lock flight{m_flight_mutex};
        if (s.queue_id == 0 || s.queue_id > m_queues.size() || s.tick == 0 ||
            !m_queues[s.queue_id - 1].alive ||
            m_queues[s.queue_id - 1].generation != s.queue_generation) {
            return SyncWaitResult::AlreadySignaled;
        }
    }
    if (WaitForTick(s.queue_id, s.tick, 0)) {
        return SyncWaitResult::AlreadySignaled;
    }
    if (timeout_ns == 0) {
        return SyncWaitResult::TimeoutExpired;
    }
    return WaitForTick(s.queue_id, s.tick, forever ? timeout_ns : left())
               ? SyncWaitResult::ConditionSatisfied
               : SyncWaitResult::TimeoutExpired;
}

// --- Memory Pools & Buffers ---

bool DirectNvnRuntime::MemoryPoolInitialize(u64 pool_vaddr, const MemoryPoolBuilderPod& builder,
                                            GuestMemoryView& mem) {
    constexpr u64 kMaxPoolSize = 1ULL << 36; // 64 GiB upper cap prevents AlignUp u64 wrap
    if (builder.size == 0 || builder.size > kMaxPoolSize) {
        return false;
    }
    std::unique_lock pools{m_pools_mutex};
    const u32 id = AllocateSlot(m_pools, m_next_generation);
    auto& pool = m_pools[id - 1];
    pool.guest_vaddr = builder.storage_vaddr;
    pool.size = builder.size;
    pool.flags = builder.flags;

    const bool gpu_accessible = !HasFlag(builder.flags, MemoryPoolFlags::GpuNoAccess);
    if (gpu_accessible) {
        const u64 aligned_size = Common::AlignUp(builder.size, kGpuVaAlignment);
        pool.gpu_base = m_next_gpu_va;
        m_next_gpu_va += aligned_size;

        pool.host_visible = !HasFlag(builder.flags, MemoryPoolFlags::CpuNoAccess);
        m_pool_intervals.emplace(pool.gpu_base, id);
    }

    return WriteHeader(pool_vaddr, Magic::MemoryPool, id, pool.generation, mem);
}

vk::Buffer DirectNvnRuntime::CreatePoolBuffer(const MemoryPoolEntry& pool,
                                              Vulkan::MemoryUsage usage) const {
    const VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = pool.size,
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                 VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    return m_memory_allocator.CreateBuffer(info, usage);
}

void DirectNvnRuntime::EnsurePoolBuffer(MemoryPoolEntry& pool, const GuestMemoryView& mem) {
    if (pool.vk_buffer) {
        return;
    }
    std::scoped_lock contents{ContentsLock(pool)};
    // Video memory even when the CPU writes it: shaders are several times slower on system memory.
    const Vulkan::MemoryUsage usage =
        pool.host_visible ? Vulkan::MemoryUsage::Stream : Vulkan::MemoryUsage::DeviceLocal;
    try {
        pool.vk_buffer = CreatePoolBuffer(pool, usage);
    } catch (const vk::Exception&) {
        if (pool.host_visible) {
            throw; // the allocator has already tried system memory
        }
        LOG_WARNING(Render_Vulkan, "DirectNVN: no video memory for a {} MiB pool, using system memory",
                    pool.size >> 20);
        pool.vk_buffer = CreatePoolBuffer(pool, Vulkan::MemoryUsage::Upload);
    }
    if (!pool.host_visible || pool.guest_vaddr == 0) {
        return;
    }
    const auto mapped = pool.vk_buffer.Mapped();
    if (mapped.size() >= pool.size) {
        mem.ReadBytes(pool.guest_vaddr, mapped.data(), pool.size);
        pool.vk_buffer.Flush();
        if (HasFlag(pool.flags, MemoryPoolFlags::CpuCached)) {
            pool.cpu_copy.resize(Common::DivCeil(pool.size, kPoolChunk));
        }
    }
}

void DirectNvnRuntime::RecordReadBack(vk::CommandBuffer cmd, const MemoryPoolEntry& pool, u64 begin,
                                      u64 end) {
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        VkMemoryBarrier{
                            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .pNext = nullptr,
                            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                            .dstAccessMask =
                                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                        });
    cmd.CopyBuffer(*pool.vk_buffer, *pool.read_back, VkBufferCopy{begin, begin, end - begin});
    // Later GPU writes to the pool wait for the copy too.
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                        VkMemoryBarrier{
                            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .pNext = nullptr,
                            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                        });
}

void DirectNvnRuntime::EnsureReadBack(MemoryPoolEntry& pool, u64 offset, u64 size) {
    if (!pool.read_back) {
        pool.read_back = CreatePoolBuffer(pool, Vulkan::MemoryUsage::Download);
    } else if (offset >= pool.read_begin && offset + size <= pool.read_end) {
        return;
    }
    const bool empty = pool.read_end == 0;
    const u64 begin = empty ? offset : (std::min)(pool.read_begin, offset);
    const u64 end = (std::max)(pool.read_end, offset + size);
    auto cmd_alloc = AllocateCommandBuffer();
    vk::CommandBuffer cmd(cmd_alloc.get(), m_device.GetDispatchLoader());
    cmd.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });
    RecordReadBack(cmd, pool, begin, end);
    cmd.End();
    const auto fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc.get();
    SubmitGraphicsQueue(
        {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .pNext = nullptr,
            .waitSemaphoreCount = 0,
            .pWaitSemaphores = nullptr,
            .pWaitDstStageMask = nullptr,
            .commandBufferCount = 1,
            .pCommandBuffers = &raw_cmd,
            .signalSemaphoreCount = 0,
            .pSignalSemaphores = nullptr,
        },
        *fence);
    fence.Wait(); // earlier copies are done as well
    pool.read_begin = begin;
    pool.read_end = end;
    pool.sent.clear();
}

void DirectNvnRuntime::MemoryPoolFinalize(u64 pool_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size()) {
        return;
    }
    auto& pool = m_pools[hdr->id - 1];
    if (!pool.alive || pool.generation != hdr->generation) {
        return;
    }
    std::unique_lock pools{m_pools_mutex};
    if (pool.gpu_base != 0) {
        m_pool_intervals.erase(pool.gpu_base);
    }
    std::vector<std::shared_ptr<const RecordedCommandList>> dropped; // freed after the lock
    std::scoped_lock lists_lock{m_lists_mutex};
    const auto lists_begin = m_list_memory.lower_bound({hdr->id, 0});
    const auto lists_end = m_list_memory.lower_bound({hdr->id + 1, 0});
    for (auto it = lists_begin; it != lists_end; ++it) {
        dropped.push_back(DropList(it->second.handle));
    }
    m_list_memory.erase(lists_begin, lists_end);
    if (pool.vk_buffer) {
        DeferredResource def{};
        def.retired_tick = m_global_submitted_tick;
        def.buffer = std::move(pool.vk_buffer);
        m_deferred_destruction.push_back(std::move(def));
        DeferredResource copy{};
        copy.retired_tick = m_global_submitted_tick;
        copy.buffer = std::move(pool.read_back);
        m_deferred_destruction.push_back(std::move(copy));
    }
    pool.alive = false;
    pool.changed = false;
    pool.gpu_changed = false;
    pool.gpu_written.clear();
    ClearHeader(pool_vaddr, mem);
}

u64 DirectNvnRuntime::MemoryPoolMap(u64 pool_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size()) {
        return 0;
    }
    const auto& pool = m_pools[hdr->id - 1];
    if (!pool.alive || pool.generation != hdr->generation ||
        HasFlag(pool.flags, MemoryPoolFlags::CpuNoAccess)) {
        return 0;
    }
    return pool.guest_vaddr;
}

/// The submission being replayed writes there. Only for the replay, which alone changes the set.
void DirectNvnRuntime::NoteGpuWrite(MemoryPoolEntry& pool, u64 offset, u64 size) {
    constexpr u64 kPage = 4096; // keeps the set small
    pool.gpu_changed = true;
    const auto range = SentRange::right_open(Common::AlignDown(offset, kPage),
                                             Common::AlignUp(offset + size, kPage));
    if (size != 0 && !boost::icl::contains(pool.gpu_written, range)) {
        std::scoped_lock contents{ContentsLock(pool)};
        pool.gpu_written += range;
    }
}

/// Sends guest bytes to the GPU's copy of a pool. The GPU keeps its own results in cached pools, so
/// there only what the CPU changed is sent. A flush also sends bytes the CPU set to the same value
/// again, where the GPU may have written.
void DirectNvnRuntime::SyncPool(MemoryPoolEntry& pool, u64 offset, u64 size, PoolSync mode,
                                const GuestMemoryView& mem) {
    const auto mapped = pool.vk_buffer.Mapped();
    if (mode == PoolSync::Flushed && pool.read_back) {
        // Other changes reach the read back copy with the submission that sends them.
        mem.ReadBytes(pool.guest_vaddr + offset, pool.read_back.Mapped().data() + offset, size);
        pool.read_back.Flush();
        if (pool.read_tick > SafeCompletedTick()) {
            // A copy still running may put the old bytes back.
            pool.sent[kNextTick] += SentRange::right_open(offset, offset + size);
            pool.changed = true;
        }
    }
    if (pool.cpu_copy.empty()) {
        mem.ReadBytes(pool.guest_vaddr + offset, mapped.data() + offset, size);
        pool.vk_buffer.Flush();
        pool.changed = true;
        if (pool.read_back) {
            pool.sent[kNextTick] += SentRange::right_open(offset, offset + size);
        }
        return;
    }
    std::array<u8, kPoolChunk> guest;
    for (u64 at = offset; at < offset + size;) {
        auto& chunk = pool.cpu_copy[at / kPoolChunk];
        const u64 begin = at % kPoolChunk;
        const u64 part = (std::min)(kPoolChunk - begin, offset + size - at);
        if (!chunk) {
            // shortcut: takes the whole chunk from the CPU, which loses GPU results that reached it
            // unseen (behind a bare pointer, past the synced part). Track those when a game does it.
            const u64 start = at - begin;
            const u64 whole = (std::min)(kPoolChunk, pool.size - start);
            chunk = std::make_unique<u8[]>(kPoolChunk);
            mem.ReadBytes(pool.guest_vaddr + start, chunk.get(), whole);
            std::memcpy(mapped.data() + start, chunk.get(), whole);
            pool.changed = true;
        } else if (mode != PoolSync::FirstUse) {
            const u8* now = mem.TryGetSpan(pool.guest_vaddr + at, part);
            if (now == nullptr) {
                mem.ReadBytes(pool.guest_vaddr + at, guest.data(), part);
                now = guest.data();
            }
            if (mode == PoolSync::Flushed) {
                const auto copy = [&](u64 from, u64 to) {
                    std::memcpy(chunk.get() + from % kPoolChunk, now + (from - at), to - from);
                    std::memcpy(mapped.data() + from, chunk.get() + from % kPoolChunk, to - from);
                };
                // Games flush far more than they change. Bytes equal to the last ones sent only need
                // sending again where the GPU may have replaced them.
                // shortcut: pools with a read back copy still send everything.
                u64 done = at;
                if (!pool.read_back) {
                    ForEachMissing(pool.gpu_written, at, at + part, [&](u64 from, u64 to) {
                        if (done < from) {
                            copy(done, from);
                        }
                        CopyChangedBytes({now + (from - at), to - from},
                                         {chunk.get() + from % kPoolChunk, to - from},
                                         mapped.subspan(from, to - from));
                        done = to;
                    });
                }
                if (done < at + part) {
                    copy(done, at + part);
                }
            } else {
                pool.changed |= CopyChangedBytes({now, part}, {chunk.get() + begin, part},
                                                 mapped.subspan(at, part));
            }
        }
        at += part;
    }
    pool.vk_buffer.Flush();
}

/// The CPU has these bytes from the GPU: they are not a change to send back.
void DirectNvnRuntime::NoteCpuCopy(MemoryPoolEntry& pool, u64 offset, u64 size,
                                   const GuestMemoryView& mem) {
    for (u64 at = offset; !pool.cpu_copy.empty() && at < offset + size;) {
        const u64 part = (std::min)(kPoolChunk - at % kPoolChunk, offset + size - at);
        if (const auto& chunk = pool.cpu_copy[at / kPoolChunk]) {
            mem.ReadBytes(pool.guest_vaddr + at, chunk.get() + at % kPoolChunk, part);
        }
        at += part;
    }
}

void DirectNvnRuntime::MemoryPoolFlushMappedRange(u64 pool_vaddr, s64 offset, u64 size,
                                                  const GuestMemoryView& mem) {
    std::shared_lock pools{m_pools_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size() || offset < 0 || size == 0) {
        return;
    }
    auto& pool = m_pools[hdr->id - 1];
    const u64 uoffset = static_cast<u64>(offset);
    if (!pool.alive || pool.generation != hdr->generation || uoffset > pool.size ||
        size > pool.size - uoffset) {
        return;
    }
    std::scoped_lock contents{ContentsLock(pool)};
    if (pool.vk_buffer && pool.host_visible && pool.guest_vaddr != 0 &&
        uoffset <= (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
        auto mapped = pool.vk_buffer.Mapped();
        if (uoffset <= mapped.size() && size <= mapped.size() - uoffset) {
            SyncPool(pool, uoffset, size, PoolSync::Flushed, mem);
        }
    }
}

void DirectNvnRuntime::MemoryPoolInvalidateMappedRange(u64 pool_vaddr, s64 offset, u64 size,
                                                       GuestMemoryView& mem) {
    if (InvalidatePool(pool_vaddr, offset, size, false, mem)) {
        return;
    }
    // The first read back of a range records a copy, which a replay must not do at the same time.
    const ReplayOwner owner{*this, mem};
    InvalidatePool(pool_vaddr, offset, size, true, mem);
}

bool DirectNvnRuntime::InvalidatePool(u64 pool_vaddr, s64 offset, u64 size, bool grow,
                                      GuestMemoryView& mem) {
    std::shared_lock pools{m_pools_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size() || offset < 0 || size == 0) {
        return true;
    }
    auto& pool = m_pools[hdr->id - 1];
    const u64 uoffset = static_cast<u64>(offset);
    if (!pool.alive || pool.generation != hdr->generation || uoffset > pool.size ||
        size > pool.size - uoffset) {
        return true;
    }
    std::scoped_lock contents{ContentsLock(pool)};
    if (pool.vk_buffer && pool.host_visible && pool.guest_vaddr != 0 &&
        uoffset <= (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
        if (grow) {
            EnsureReadBack(pool, uoffset, size);
        } else if (!pool.read_back || uoffset < pool.read_begin || uoffset + size > pool.read_end) {
            return false;
        }
        if (!pool.sent.empty()) {
            NoteCompletions();
        }
        pool.sent.erase(pool.sent.begin(), pool.sent.upper_bound(SafeCompletedTick()));
        // shortcut: CPU writes after a flush are kept where the console would drop them. Restore the
        // flushed bytes from cpu_copy when a game relies on that.
        boost::icl::interval_set<u64> ranges{SentRange::right_open(uoffset, uoffset + size)};
        for (const auto& [tick, sent] : pool.sent) {
            ranges -= sent;
        }
        pool.read_back.Invalidate();
        const auto mapped = pool.read_back.Mapped();
        if (mapped.size() < pool.size) {
            return true;
        }
        for (const auto& range : ranges) {
            const u64 length = range.upper() - range.lower();
            mem.WriteBytes(pool.guest_vaddr + range.lower(), mapped.data() + range.lower(), length);
            NoteCpuCopy(pool, range.lower(), length, mem);
        }
    }
    return true;
}

NvnBufferAddress DirectNvnRuntime::MemoryPoolGetBufferAddress(u64 pool_vaddr,
                                                              const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size()) {
        return 0;
    }
    const auto& pool = m_pools[hdr->id - 1];
    return (pool.alive && pool.generation == hdr->generation) ? pool.gpu_base : 0;
}

u64 DirectNvnRuntime::MemoryPoolGetSize(u64 pool_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size()) {
        return 0;
    }
    const auto& pool = m_pools[hdr->id - 1];
    return (pool.alive && pool.generation == hdr->generation) ? pool.size : 0;
}

u32 DirectNvnRuntime::MemoryPoolGetFlags(u64 pool_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
    if (!hdr || hdr->id > m_pools.size()) {
        return 0;
    }
    const auto& pool = m_pools[hdr->id - 1];
    return (pool.alive && pool.generation == hdr->generation) ? pool.flags : 0;
}

std::optional<DirectNvnRuntime::ResolvedBuffer> DirectNvnRuntime::ResolveGpuAddress(
    NvnBufferAddress address, u64 access_size, const GuestMemoryView& mem) {
    auto resolved = LocateGpuAddress(address, access_size);
    if (resolved) {
        auto& pool = m_pools[resolved->pool_id - 1];
        EnsurePoolBuffer(pool, mem);
        resolved->vk_buffer = *pool.vk_buffer;
    }
    return resolved;
}

std::optional<DirectNvnRuntime::ResolvedBuffer> DirectNvnRuntime::LocateGpuAddress(
    NvnBufferAddress address, u64 access_size) const {
    if (address == 0 || m_pool_intervals.empty()) {
        return std::nullopt;
    }
    auto it = m_pool_intervals.upper_bound(address);
    if (it == m_pool_intervals.begin()) {
        return std::nullopt;
    }
    --it;
    const u32 pool_id = it->second;
    if (pool_id == 0 || pool_id > m_pools.size()) {
        return std::nullopt;
    }
    const auto& pool = m_pools[pool_id - 1];
    if (!pool.alive || address < pool.gpu_base) {
        return std::nullopt;
    }
    const u64 offset = address - pool.gpu_base;
    if (offset > pool.size || access_size > pool.size - offset) {
        return std::nullopt;
    }
    return ResolvedBuffer{
        .pool_id = pool_id,
        .vk_buffer = pool.vk_buffer ? *pool.vk_buffer : VK_NULL_HANDLE,
        .offset = offset,
        .remaining_size = pool.size - offset,
    };
}

bool DirectNvnRuntime::BufferInitialize(u64 buffer_vaddr, const BufferBuilderPod& builder,
                                        GuestMemoryView& mem) {
    const auto phdr = ReadAndVerifyHeader(builder.pool_vaddr, Magic::MemoryPool, mem);
    if (!phdr || phdr->id > m_pools.size()) {
        return false;
    }
    const auto& pool = m_pools[phdr->id - 1];
    if (!pool.alive || pool.generation != phdr->generation || builder.offset > pool.size ||
        builder.size > pool.size - builder.offset) {
        return false;
    }
    BufferEntry buf{.generation = m_next_generation++, .alive = true};
    buf.pool_id = phdr->id;
    buf.pool_generation = pool.generation;
    buf.pool_vaddr = builder.pool_vaddr;
    buf.offset = builder.offset;
    buf.size = builder.size;
    buf.gpu_addr = pool.gpu_base != 0 ? (pool.gpu_base + builder.offset) : 0;
    const u32 id = m_buffers.Add(buf);
    return id != 0 && WriteHeader(buffer_vaddr, Magic::Buffer, id, buf.generation, mem);
}

void DirectNvnRuntime::BufferFinalize(u64 buffer_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return;
    }
    if (m_buffers.Remove(hdr->id, hdr->generation)) {
        ClearHeader(buffer_vaddr, mem);
    }
}

NvnBufferAddress DirectNvnRuntime::BufferGetAddress(u64 buffer_vaddr,
                                                    const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    return (buf.alive && buf.generation == hdr->generation) ? buf.gpu_addr : 0;
}

u64 DirectNvnRuntime::BufferGetSize(u64 buffer_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    return (buf.alive && buf.generation == hdr->generation) ? buf.size : 0;
}

u64 DirectNvnRuntime::BufferMap(u64 buffer_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    if (!buf.alive || buf.generation != hdr->generation || buf.pool_id == 0 ||
        buf.pool_id > m_pools.size()) {
        return 0;
    }
    const auto& pool = m_pools[buf.pool_id - 1];
    if (!pool.alive || pool.generation != buf.pool_generation ||
        HasFlag(pool.flags, MemoryPoolFlags::CpuNoAccess) || pool.guest_vaddr == 0) {
        return 0;
    }
    return pool.guest_vaddr + buf.offset;
}

u64 DirectNvnRuntime::BufferGetMemoryPool(u64 buffer_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    return (buf.alive && buf.generation == hdr->generation) ? buf.pool_vaddr : 0;
}

s64 DirectNvnRuntime::BufferGetMemoryOffset(u64 buffer_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    return (buf.alive && buf.generation == hdr->generation) ? static_cast<s64>(buf.offset) : 0;
}

void DirectNvnRuntime::BufferInvalidateMappedRange(u64 buffer_vaddr, s64 offset, u64 size,
                                                   GuestMemoryView& mem) {
    if (offset >= 0) {
        MemoryPoolInvalidateMappedRange(BufferGetMemoryPool(buffer_vaddr, mem),
                                        BufferGetMemoryOffset(buffer_vaddr, mem) + offset, size, mem);
    }
}

void DirectNvnRuntime::BufferFlushMappedRange(u64 buffer_vaddr, s64 offset, u64 size,
                                              const GuestMemoryView& mem) {
    std::shared_lock pools{m_pools_mutex};
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size() || offset < 0 || size == 0) {
        return;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    if (!buf.alive || buf.generation != hdr->generation || buf.pool_id == 0 ||
        buf.pool_id > m_pools.size()) {
        return;
    }
    const u64 rel_off = static_cast<u64>(offset);
    if (rel_off > buf.size || size > buf.size - rel_off) {
        return;
    }
    auto& pool = m_pools[buf.pool_id - 1];
    if (!pool.alive || pool.generation != buf.pool_generation ||
        buf.offset > (std::numeric_limits<u64>::max)() - rel_off) {
        return;
    }
    const u64 uoffset = buf.offset + rel_off;
    if (uoffset > pool.size || size > pool.size - uoffset) {
        return;
    }
    std::scoped_lock contents{ContentsLock(pool)};
    if (pool.vk_buffer && pool.host_visible && pool.guest_vaddr != 0 &&
        uoffset <= (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
        auto mapped = pool.vk_buffer.Mapped();
        if (uoffset <= mapped.size() && size <= mapped.size() - uoffset) {
            SyncPool(pool, uoffset, size, PoolSync::Flushed, mem);
        }
    }
}

// --- Textures, Samplers & Windows ---

DirectNvnRuntime::FormatBlock DirectNvnRuntime::GetFormatBlock(Format fmt) {
    FormatBlock block{1, 1, BytesPerPixel(fmt)};
    if (GetAstcBlockDimensions(fmt, block.width, block.height)) {
        block.bytes = 16;
    } else if (fmt >= Format::RGB_DXT1 && fmt <= Format::BPTC_UFLOAT) {
        const bool half_block = fmt == Format::RGB_DXT1 || fmt == Format::RGBA_DXT1 ||
                           fmt == Format::RGB_DXT1_SRGB || fmt == Format::RGBA_DXT1_SRGB ||
                           fmt == Format::RGTC1_UNORM || fmt == Format::RGTC1_SNORM;
        block = {4, 4, half_block ? 8U : 16U};
    }
    return block;
}

u64 DirectNvnRuntime::TextureBuilderGetStorageSize(const TextureBuilderPod& builder) const {
    const FormatBlock block = GetFormatBlock(static_cast<Format>(builder.format));
    const auto target = static_cast<TextureTarget>(builder.target);
    const u32 levels = std::clamp(builder.levels, 1U, 16U);
    const u32 samples = std::max(1U, builder.samples);
    if (builder.stride != 0) {
        return Common::AlignUp(
            u64{builder.stride} * Common::DivCeil(std::max(1U, builder.height), block.height), 512ULL);
    }
    const u32 width = std::max(1U, builder.width);
    if (target == TextureTarget::TargetBuffer) {
        return Common::AlignUp(u64{width} * block.bytes, 512ULL);
    }
    const bool is_1d = target == TextureTarget::Target1D || target == TextureTarget::Target1DArray;
    const u32 layers = TextureLayers(target, builder.height, builder.depth);
    return GetTiledLayout(block.width, block.height, block.bytes, width,
                          is_1d ? 1U : std::max(1U, builder.height),
                          target == TextureTarget::Target3D ? std::max(1U, builder.depth) : 1U,
                          levels, layers > 1)
               .layer_size *
           layers * samples;
}

u64 DirectNvnRuntime::TextureBuilderGetStorageAlignment(const TextureBuilderPod&) const {
    return 512ULL;
}

void DirectNvnRuntime::EnsureImage(TextureEntry& tex) {
    if (tex.gpu->image) {
        return;
    }
    tex.gpu->image = m_memory_allocator.CreateImage(tex.image_info);
    if (GetTextureView(tex, {}, ViewUse::Sampled) != VK_NULL_HANDLE) {
        tex.gpu->image_view = std::move(tex.gpu->views.back().view);
        tex.gpu->views.clear();
    }
}

VkImageView DirectNvnRuntime::GetTextureView(TextureEntry& tex, const TextureViewPod& view,
                                             ViewUse use,
                                             std::optional<Shader::TextureType> shader_type) {
    EnsureImage(tex);
    const TextureViewPod key = view.flags != 0 ? view : TextureViewPod{};
    if (key.flags == 0 && use == ViewUse::Sampled && tex.gpu->image_view &&
        (!shader_type || ShaderViewType(ToVkViewType(tex.target), *shader_type) ==
                             ToVkViewType(tex.target))) {
        return *tex.gpu->image_view;
    }
    for (const auto& cached : tex.gpu->views) {
        if (cached.use == use && cached.pod == key && cached.shader_type == shader_type) {
            return *cached.view;
        }
    }
    const auto has = [&key](TextureViewFlags flag) { return (key.flags & flag) != 0; };
    Format format = tex.format;
    if (has(ViewHasFormat)) {
        const auto wanted = static_cast<Format>(key.format);
        if (ToVkFormat(wanted) != VK_FORMAT_UNDEFINED && !IsDepthFormat(wanted) &&
            !IsDepthFormat(tex.format) &&
            GetFormatBlock(wanted).bytes == GetFormatBlock(tex.format).bytes) {
            format = wanted;
        } else {
            RecordUnsupportedCall("nvnTextureViewSetFormat(incompatible)");
        }
    }
    auto target = has(ViewHasTarget) ? static_cast<TextureTarget>(key.target) : tex.target;
    const bool is_3d = tex.target == TextureTarget::Target3D;
    const u32 base_level = has(ViewHasLevels) ? std::min<u32>(key.min_level, tex.levels - 1) : 0U;
    u32 level_count = tex.levels - base_level;
    if (has(ViewHasLevels) && key.num_levels != 0) {
        level_count = std::min<u32>(level_count, key.num_levels);
    }
    // Slices of a 3D image are layers only for 2D (array) views.
    const u32 available = is_3d && use == ViewUse::Attachment
                              ? std::max(1U, tex.depth >> base_level)
                              : tex.layers;
    const u32 base_layer = has(ViewHasLayers) ? std::min<u32>(key.min_layer, available - 1) : 0U;
    u32 layer_count = available - base_layer;
    if (has(ViewHasLayers) && key.num_layers != 0) {
        layer_count = std::min<u32>(layer_count, key.num_layers);
    }
    VkImageViewType type = is_3d ? VK_IMAGE_VIEW_TYPE_3D : ToVkViewType(target);
    if (shader_type) {
        type = ShaderViewType(type, *shader_type);
    }
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    if (use == ViewUse::Attachment) {
        type = VK_IMAGE_VIEW_TYPE_2D;
        level_count = 1;
        layer_count = 1;
        usage = IsDepthFormat(tex.format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                          : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    } else if (use == ViewUse::Storage) {
        if (!tex.storage) {
            return VK_NULL_HANDLE;
        }
        if (format == Format::RGBA8_SRGB) {
            format = Format::RGBA8;
        } else if (format == Format::BGRA8_SRGB) {
            format = Format::BGRA8;
        } else if (format == Format::RGB9E5F) {
            format = Format::R32UI;
        }
        level_count = 1;
        usage = VK_IMAGE_USAGE_STORAGE_BIT;
        if (type == VK_IMAGE_VIEW_TYPE_CUBE || type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
            type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        }
    }
    switch (type) {
    case VK_IMAGE_VIEW_TYPE_1D:
    case VK_IMAGE_VIEW_TYPE_2D:
        layer_count = 1;
        break;
    case VK_IMAGE_VIEW_TYPE_CUBE:
    case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:
        if (layer_count < 6) {
            type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        } else {
            layer_count = type == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : layer_count / 6 * 6;
        }
        break;
    default:
        break;
    }
    // NVNtextureSwizzle is ZERO, ONE, R, G, B, A: VkComponentSwizzle without its leading IDENTITY.
    VkComponentMapping components{};
    if (use == ViewUse::Sampled) {
        const auto& swizzle = has(ViewHasSwizzle) ? key.swizzle : tex.swizzle;
        const auto component = [&swizzle](std::size_t i) {
            return static_cast<VkComponentSwizzle>(std::min<u32>(swizzle[i], 5U) + 1U);
        };
        components = {component(0), component(1), component(2), component(3)};
    }
    const u32 ds_mode =
        has(ViewHasDepthStencilMode) ? key.depth_stencil_mode : tex.depth_stencil_mode;
    const bool stencil = ds_mode == 1 && (tex.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    const VkImageViewUsageCreateInfo usage_info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
        .pNext = nullptr,
        .usage = usage,
    };
    tex.gpu->views.push_back({
        .pod = key,
        .use = use,
        .shader_type = shader_type,
        .view = m_device.GetLogical().CreateImageView({
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = &usage_info,
            .flags = 0,
            .image = *tex.gpu->image,
            .viewType = type,
            .format = IsAstc(format) && IsBc3(tex.vk_format) ? AstcToBc3(ToVkFormat(format))
                                                             : ToVkFormat(format),
            .components = components,
            .subresourceRange =
                {
                    .aspectMask = use == ViewUse::Attachment                    ? tex.aspect
                                  : stencil ? VK_IMAGE_ASPECT_STENCIL_BIT
                                  : (tex.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
                                      ? VK_IMAGE_ASPECT_DEPTH_BIT
                                      : VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel = base_level,
                    .levelCount = level_count,
                    .baseArrayLayer = base_layer,
                    .layerCount = layer_count,
                },
        }),
    });
    return *tex.gpu->views.back().view;
}

bool DirectNvnRuntime::TextureInitialize(u64 texture_vaddr, const TextureBuilderPod& builder,
                                         GuestMemoryView& mem) {
    const Format fmt = static_cast<Format>(builder.format);
    VkFormat vk_fmt = ToVkFormat(fmt);
    constexpr u32 kMaxTextureDim = 16384U;
    if (vk_fmt == VK_FORMAT_UNDEFINED || builder.width == 0 || builder.height == 0 ||
        builder.width > kMaxTextureDim || builder.height > kMaxTextureDim) {
        LOG_ERROR(Render_Vulkan, "DirectNVN: unsupported texture format={} {}x{}", builder.format,
                  builder.width, builder.height);
        return false;
    }
    const auto target = static_cast<TextureTarget>(builder.target);
    const bool is_1d = target == TextureTarget::Target1D || target == TextureTarget::Target1DArray;
    const bool is_3d = target == TextureTarget::Target3D;
    const bool is_cube =
        target == TextureTarget::TargetCubemap || target == TextureTarget::TargetCubemapArray;
    // shortcut: BC1 is not used when the setting asks for it. Add it for cards with 4 GB.
    if (IsAstc(fmt) && !is_1d && !is_3d && m_device.IsOptimalBcnSupported() &&
        Settings::GetAstcRecompression() != Settings::AstcRecompression::Uncompressed) {
        vk_fmt = AstcToBc3(vk_fmt);
    }
    const u32 height = is_1d ? 1U : builder.height;
    const u32 depth = is_3d ? std::max(1U, builder.depth) : 1U;
    const u32 layers = TextureLayers(target, builder.height, builder.depth);
    const u32 max_levels = 32U - std::countl_zero(std::max({builder.width, height, depth}));
    const u32 levels = std::clamp(builder.levels, 1U, max_levels);
    if (depth > 2048U || layers > 2048U || (is_cube && builder.width != builder.height)) {
        LOG_ERROR(Render_Vulkan, "DirectNVN: unsupported texture target={} {}x{}x{}",
                  builder.target, builder.width, builder.height, builder.depth);
        return false;
    }
    if (builder.samples > 1) {
        // shortcut: multisample textures are single-sample images. Upgrade when a game needs MSAA.
        RecordUnsupportedCall("nvnTextureBuilderSetSamples");
    }

    u32 pool_id = 0;
    u32 pool_generation = 0;
    if (builder.pool_vaddr != 0) {
        if (auto phdr = ReadAndVerifyHeader(builder.pool_vaddr, Magic::MemoryPool, mem)) {
            pool_id = phdr->id;
            pool_generation = phdr->generation;
        }
    }

    // Games make their render targets anew each frame and expect what the memory held before.
    if (pool_id != 0 && builder.packaged_size == 0) {
        std::scoped_lock lock{m_texture_changes_mutex};
        const auto same = std::ranges::find_if(m_finalized_textures, [&](const auto& finalized) {
            const auto& old = m_textures[finalized.first - 1];
            return old.pool_id == pool_id && old.pool_generation == pool_generation &&
                   old.builder == builder;
        });
        if (same != m_finalized_textures.end()) {
            const u32 id = same->first;
            m_finalized_textures.erase(same);
            m_renewed_textures.push_back(id);
            return WriteHeader(texture_vaddr, Magic::Texture, id, m_textures[id - 1].generation,
                               mem);
        }
    }

    const bool is_depth = IsDepthFormat(fmt);
    const bool is_compressed = (static_cast<u32>(fmt) >= static_cast<u32>(Format::RGB_DXT1) &&
                                static_cast<u32>(fmt) <= static_cast<u32>(Format::BPTC_UFLOAT));
    constexpr auto optimal = Vulkan::FormatType::Optimal;
    const bool is_srgb8 = fmt == Format::RGBA8_SRGB || fmt == Format::BGRA8_SRGB;
    const bool storage =
        !is_depth && !is_compressed &&
        (is_srgb8 || fmt == Format::RGB9E5F || // written through a view of another format
         m_device.IsFormatSupported(vk_fmt, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, optimal));
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (is_depth) {
        usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    } else if (!is_compressed &&
               m_device.IsFormatSupported(vk_fmt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, optimal)) {
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (storage) {
        usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    VkImageCreateFlags create_flags = 0;
    if (!is_depth) {
        create_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    }
    if (is_compressed) {
        // Games compress on the GPU by drawing blocks through an integer view of the texture.
        create_flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (is_cube) {
        create_flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }
    if (is_3d) {
        create_flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    }

    const VkImageAspectFlags aspect =
        is_depth ? (fmt == Format::Depth24Stencil8 || fmt == Format::Depth32FStencil8
                        ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                        : VK_IMAGE_ASPECT_DEPTH_BIT)
                 : VK_IMAGE_ASPECT_COLOR_BIT;

    const VkImageCreateInfo image_info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = create_flags,
        .imageType = is_3d   ? VK_IMAGE_TYPE_3D
                     : is_1d ? VK_IMAGE_TYPE_1D
                             : VK_IMAGE_TYPE_2D,
        .format = vk_fmt,
        .extent = {builder.width, height, depth},
        .mipLevels = levels,
        .arrayLayers = layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };

    TextureEntry tex{.generation = m_next_generation++, .alive = true};
    tex.gpu = std::make_shared<TextureContents>();
    tex.builder = builder;
    tex.pool_id = pool_id;
    tex.pool_generation = pool_generation;
    tex.pool_vaddr = builder.pool_vaddr;
    tex.pool_offset = builder.pool_offset;
    tex.target = static_cast<TextureTarget>(builder.target);
    tex.format = fmt;
    tex.flags = builder.flags;
    tex.vk_format = vk_fmt;
    tex.aspect = aspect;
    tex.width = builder.width;
    tex.height = height;
    tex.depth = depth;
    tex.layers = layers;
    tex.swizzle = builder.swizzle;
    tex.depth_stencil_mode = builder.depth_stencil_mode;
    tex.storage = storage;
    tex.gpu->packaged_size = builder.packaged_size;
    tex.packaged_block_height_log2 = builder.packaged_size != 0
                                         ? std::optional<u32>{builder.packaged_block_height_log2}
                                         : std::nullopt;
    tex.stride = builder.stride;
    tex.levels = levels;
    tex.samples = builder.samples;
    tex.storage_size = TextureBuilderGetStorageSize(builder);
    tex.image_info = image_info;
    const bool packaged_in_pool =
        pool_id != 0 && pool_id <= m_pools.size() && m_pools[pool_id - 1].guest_vaddr != 0 &&
        builder.packaged_data_vaddr == m_pools[pool_id - 1].guest_vaddr + tex.pool_offset &&
        tex.pool_offset <= m_pools[pool_id - 1].size &&
        tex.gpu->packaged_size <= m_pools[pool_id - 1].size - tex.pool_offset;
    if (builder.packaged_data_vaddr != 0 && packaged_in_pool && tex.gpu->packaged_size != 0) {
        // The first use reads the texels from the pool.
    } else if (builder.packaged_data_vaddr != 0) {
        // The game may free its copy once the texture is initialized.
        tex.packaged_data.resize(tex.gpu->packaged_size);
        if (tex.packaged_data.empty() ||
            !mem.ReadBytes(builder.packaged_data_vaddr, tex.packaged_data.data(),
                           tex.packaged_data.size())) {
            tex.gpu->packaged_size = 0;
            RecordUnsupportedCall("nvnTextureBuilderSetPackagedTextureData(without layout)");
        }
    } else if (tex.gpu->packaged_size == 0 && tex.stride == 0 && tex.samples <= 1 && !is_depth &&
               target != TextureTarget::TargetBuffer && pool_id != 0 && pool_id <= m_pools.size() &&
               m_pools[pool_id - 1].guest_vaddr != 0 && m_pools[pool_id - 1].host_visible &&
               tex.pool_offset <= m_pools[pool_id - 1].size &&
               tex.storage_size <= m_pools[pool_id - 1].size - tex.pool_offset &&
               tex.storage_size <= UINT32_MAX) {
        // The CPU can load the texels straight into the pool.
        // shortcut: they are copied once, at the first use. Copy again on a flush of their range
        // when a game rewrites a texture in place.
        tex.gpu->packaged_size = static_cast<u32>(tex.storage_size);
    }

    tex.initial_packaged_size = tex.gpu->packaged_size;
    const u32 generation = tex.generation;
    const u32 id = m_textures.Add(std::move(tex));
    if (id != 0) {
        std::scoped_lock lock{m_texture_changes_mutex};
        m_new_textures.emplace_back(id, generation);
    }
    return id != 0 && WriteHeader(texture_vaddr, Magic::Texture, id, generation, mem);
}

void DirectNvnRuntime::TextureFinalize(u64 texture_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return;
    }
    auto& tex = m_textures[hdr->id - 1];
    if (!tex.alive || tex.generation != hdr->generation) {
        return;
    }
    // The GPU reads the pool's descriptor, not this object, so commands recorded so far may still
    // use the texture when the game submits them.
    // shortcut: kept for two presents, longer if a game submits older command buffers.
    u64 release = 2;
    {
        std::scoped_lock lock{m_work_mutex};
        release += m_queued_presents;
    }
    ClearHeader(texture_vaddr, mem);
    std::scoped_lock lock{m_texture_changes_mutex};
    m_finalized_textures.emplace_back(hdr->id, release);
}

void DirectNvnRuntime::ApplyTextureChanges() {
    std::scoped_lock lock{m_texture_changes_mutex};
    // The CPU may have loaded other texels since, unless the GPU wrote the memory.
    const auto renew = [this](TextureEntry& tex) {
        if (!tex.gpu->gpu_written) {
            ReleaseTexture(tex);
            tex.gpu->current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
            tex.gpu->linear_upload_tick = 0;
            tex.gpu->packaged_size = tex.initial_packaged_size;
        }
    };
    for (const auto& [id, generation] : m_new_textures) {
        if (m_live_textures.size() < id) {
            m_live_textures.resize(id);
        }
        m_live_textures[id - 1] = generation;
        auto& tex = m_textures[id - 1];
        if (tex.pool_id == 0 || tex.builder.packaged_size != 0) {
            continue;
        }
        const std::pair key{tex.pool_id, tex.pool_offset};
        const auto [begin, end] = m_textures_by_memory.equal_range(key);
        const auto same = std::find_if(begin, end, [&](const auto& other) {
            const auto& old = m_textures[other.second - 1];
            return old.pool_generation == tex.pool_generation && old.builder == tex.builder;
        });
        if (same != end) {
            tex.gpu = m_textures[same->second - 1].gpu;
            renew(tex);
        }
        m_textures_by_memory.emplace(key, id);
    }
    m_new_textures.clear();
    for (const u32 id : m_renewed_textures) {
        renew(m_textures[id - 1]);
    }
    m_renewed_textures.clear();
    for (const auto& change : m_new_slots) {
        auto& pool = m_texture_pools[change.pool_id - 1];
        if (pool.alive && pool.generation == change.pool_generation) {
            pool.slots[change.index] = change.slot;
        }
    }
    m_new_slots.clear();
}

void DirectNvnRuntime::ReleaseFinalizedTextures() {
    ApplyTextureChanges(); // may name a texture that goes now
    u64 presents = 0;
    {
        std::scoped_lock lock{m_work_mutex};
        presents = m_queued_presents - m_unfinished_presents + 1; // with the one that runs now
    }
    std::scoped_lock lock{m_texture_changes_mutex};
    std::erase_if(m_finalized_textures, [&](const auto& finalized) {
        if (finalized.second > presents) {
            return false;
        }
        auto& tex = m_textures[finalized.first - 1];
        const auto [begin, end] =
            m_textures_by_memory.equal_range(std::pair{tex.pool_id, tex.pool_offset});
        const auto listed = std::find_if(
            begin, end, [&](const auto& other) { return other.second == finalized.first; });
        if (listed != end) {
            m_textures_by_memory.erase(listed);
        }
        if (tex.gpu.use_count() == 1) {
            ReleaseTexture(tex);
        }
        tex.gpu.reset();
        m_live_textures[finalized.first - 1] = 0;
        m_textures.Remove(finalized.first, tex.generation);
        return true;
    });
}

void DirectNvnRuntime::ReleaseTexture(TextureEntry& tex) {
    for (auto& cached : tex.gpu->views) {
        DeferredResource view{};
        view.retired_tick = m_global_submitted_tick;
        view.image_view = std::move(cached.view);
        m_deferred_destruction.push_back(std::move(view));
    }
    tex.gpu->views.clear();
    DeferredResource def{};
    def.retired_tick = m_global_submitted_tick;
    def.image_view = std::move(tex.gpu->image_view);
    def.image = std::move(tex.gpu->image);
    m_deferred_destruction.push_back(std::move(def));
}

std::optional<DirectNvnRuntime::TextureInfo> DirectNvnRuntime::TextureGetInfo(
    u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto id = ResolveTextureId(texture_vaddr, mem);
    if (!id) {
        return std::nullopt;
    }
    const auto& tex = m_textures[*id - 1];
    TextureInfo info{tex.width, tex.height, tex.target == TextureTarget::Target3D ? tex.depth : tex.layers,
                     tex.swizzle, 0, tex.depth_stencil_mode, tex.stride};
    if (tex.pool_id != 0 && tex.pool_id <= m_pools.size() && m_pools[tex.pool_id - 1].alive) {
        info.gpu_address = m_pools[tex.pool_id - 1].gpu_base + tex.pool_offset;
    }
    return info;
}

u64 DirectNvnRuntime::TextureGetMemoryPool(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? tex.pool_vaddr : 0;
}

s64 DirectNvnRuntime::TextureGetMemoryOffset(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<s64>(tex.pool_offset) : 0;
}

u32 DirectNvnRuntime::TextureGetTarget(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<u32>(tex.target) : 0;
}

u32 DirectNvnRuntime::TextureGetFlags(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? tex.flags : 0;
}

u32 DirectNvnRuntime::TextureGetFormat(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<u32>(tex.format) : 0;
}

s32 DirectNvnRuntime::TextureGetLevels(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 1;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<s32>(tex.levels) : 1;
}

s32 DirectNvnRuntime::TextureGetSamples(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<s32>(tex.samples) : 0;
}

u64 DirectNvnRuntime::TextureGetStorageSize(u64 texture_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? tex.storage_size : 0;
}

void DirectNvnRuntime::TextureWriteTexels(u64 texture_vaddr, const TextureViewPod* view,
                                          const CopyRegion& region, u64 data_vaddr,
                                          const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size() || data_vaddr == 0) {
        return;
    }
    auto& tex = m_textures[hdr->id - 1];
    if (!tex.alive || tex.generation != hdr->generation || region.width <= 0 ||
        region.height <= 0 || region.xoffset < 0 || region.yoffset < 0) {
        return;
    }
    const u32 mip = (view != nullptr && (view->flags & 1U) != 0) ? u32{view->min_level} : 0U;
    if (mip >= tex.levels) {
        return;
    }
    const u32 mip_w = (std::max)(1U, tex.width >> mip);
    const u32 mip_h = (std::max)(1U, tex.height >> mip);
    const u32 rx = static_cast<u32>(region.xoffset);
    const u32 ry = static_cast<u32>(region.yoffset);
    const u32 rw = static_cast<u32>(region.width);
    const u32 rh = static_cast<u32>(region.height);
    if (rx > mip_w || rw > mip_w - rx || ry > mip_h || rh > mip_h - ry) {
        LOG_WARNING(Render_Vulkan,
                    "DirectNVN: TextureWriteTexels OOB region ({},{} {}x{}) vs mip {} ({}x{})", rx,
                    ry, rw, rh, mip, mip_w, mip_h);
        return;
    }
    const bool is_3d = tex.target == TextureTarget::Target3D;
    const u32 slices = static_cast<u32>((std::max)(1, region.depth));
    const u32 first_slice =
        static_cast<u32>((std::max)(0, region.zoffset)) +
        (view != nullptr && (view->flags & ViewHasLayers) != 0 ? u32{view->min_layer} : 0U);
    const u32 max_slices = is_3d ? (std::max)(1U, tex.depth >> mip) : tex.layers;
    if (first_slice >= max_slices || slices > max_slices - first_slice) {
        return;
    }
    u32 astc_bw = 0;
    u32 astc_bh = 0;
    const bool is_astc = GetAstcBlockDimensions(tex.format, astc_bw, astc_bh);
    const FormatBlock block = GetFormatBlock(tex.format);
    const u64 guest_bytes = static_cast<u64>(Common::DivCeil(rw, block.width)) *
                            Common::DivCeil(rh, block.height) * block.bytes * slices;
    const bool bc3 = is_astc && IsBc3(tex.vk_format);
    if (bc3 && !CoversBc3Blocks(static_cast<u32>(region.xoffset), static_cast<u32>(region.yoffset),
                                rw, rh, std::max(1U, tex.width >> mip),
                                std::max(1U, tex.height >> mip))) {
        RecordUnsupportedCall("ASTC texels written across BC3 blocks");
        return;
    }
    const u64 byte_size = is_astc ? DecodedAstcSize(rw, rh, slices, bc3) : guest_bytes;
    if (byte_size == 0 || byte_size > 128ULL * 1024ULL * 1024ULL) {
        return;
    }
    vk::Buffer staging = m_memory_allocator.CreateBuffer(
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = byte_size,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        },
        Vulkan::MemoryUsage::Upload);
    auto mapped = staging.Mapped();
    if (mapped.size() < byte_size) {
        return;
    }
    if (is_astc) {
        std::vector<u8> astc_src(static_cast<std::size_t>(guest_bytes));
        if (!mem.ReadBytes(data_vaddr, astc_src.data(), astc_src.size())) {
            return;
        }
        DecodeAstc(
            astc_src, rw, rh, slices, astc_bw, astc_bh, bc3,
            std::span<u8>(reinterpret_cast<u8*>(mapped.data()),
                          static_cast<std::size_t>(byte_size)));
    } else if (!mem.ReadBytes(data_vaddr, mapped.data(), byte_size)) {
        return;
    }
    staging.Flush();

    auto cmd_alloc = AllocateCommandBuffer();
    vk::CommandBuffer cmd(cmd_alloc.get(), m_device.GetDispatchLoader());
    cmd.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });
    TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkImageAspectFlags copy_aspect =
        (tex.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : tex.aspect;
    const VkBufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = copy_aspect,
                .mipLevel = mip,
                .baseArrayLayer = is_3d ? 0U : first_slice,
                .layerCount = is_3d ? 1U : slices,
            },
        .imageOffset = {region.xoffset, region.yoffset, is_3d ? static_cast<s32>(first_slice) : 0},
        .imageExtent = {rw, rh, is_3d ? slices : 1U},
    };
    cmd.CopyBufferToImage(*staging, *tex.gpu->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
    TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    cmd.End();

    auto fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc.get();
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 0,
        .pWaitSemaphores = nullptr,
        .pWaitDstStageMask = nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &raw_cmd,
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    SubmitGraphicsQueue(submit_info, *fence);
    fence.Wait();
    m_stats.direct_copies++;
}

bool DirectNvnRuntime::SamplerInitialize(u64 sampler_vaddr, const SamplerBuilderPod& builder,
                                         GuestMemoryView& mem) {
    const bool enable_aniso = builder.max_anisotropy > 1.0f;
    const auto min_filter = static_cast<MinFilter>(builder.min_filter);
    const bool has_mips = min_filter != MinFilter::Nearest && min_filter != MinFilter::Linear;
    const bool linear_mips = min_filter == MinFilter::NearestMipmapLinear ||
                             min_filter == MinFilter::LinearMipmapLinear;
    const VkSamplerReductionModeCreateInfo reduction_ci{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
        .pNext = nullptr,
        // NVN AVERAGE / MIN / MAX have Vulkan's values.
        .reductionMode = static_cast<VkSamplerReductionMode>(builder.reduction_filter),
    };
    const bool use_reduction = builder.reduction_filter != 0 && builder.reduction_filter <= 2 &&
                               m_device.IsExtSamplerFilterMinmaxSupported();
    SamplerBuilderPod settings = builder;
    settings.device_vaddr = 0;
    auto cached = std::ranges::find_if(m_sampler_cache, [&settings](const auto& entry) {
        return std::memcmp(&entry.first, &settings, sizeof(settings)) == 0;
    });
    if (cached == m_sampler_cache.end()) {
        m_sampler_cache.emplace_back(settings, m_device.GetLogical().CreateSampler({
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = use_reduction ? &reduction_ci : nullptr,
        .flags = 0,
        .magFilter = ToVkMagFilter(static_cast<MagFilter>(builder.mag_filter)),
        .minFilter = ToVkMinFilter(min_filter),
        .mipmapMode = linear_mips ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = ToVkWrapMode(static_cast<WrapMode>(builder.wrap_s)),
        .addressModeV = ToVkWrapMode(static_cast<WrapMode>(builder.wrap_t)),
        .addressModeW = ToVkWrapMode(static_cast<WrapMode>(builder.wrap_r)),
        .mipLodBias = builder.lod_bias,
        .anisotropyEnable = enable_aniso ? VK_TRUE : VK_FALSE,
        .maxAnisotropy = std::clamp(builder.max_anisotropy, 1.0f, 16.0f),
        .compareEnable = builder.compare_mode != 0 ? VK_TRUE : VK_FALSE,
        .compareOp = ToVkCompareOp(static_cast<CompareFunc>(builder.compare_func)),
        // Vulkan has no "no mipmaps" filter; 0.25 is the spec's way to stay on the base level.
        .minLod = has_mips ? builder.min_lod : 0.0f,
        .maxLod = has_mips ? (std::max)(builder.min_lod, builder.max_lod) : 0.25f,
        // shortcut: nearest fixed border colour, use VK_EXT_custom_border_color if a game needs more
        .borderColor = builder.border_color[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                       : builder.border_color[0] < 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                        : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
        .unnormalizedCoordinates = VK_FALSE,
        }));
        cached = std::prev(m_sampler_cache.end());
    }
    const u32 id = AllocateSlot(m_samplers, m_next_generation);
    m_samplers[id - 1].params = builder;
    m_samplers[id - 1].sampler = *cached->second;
    return WriteHeader(sampler_vaddr, Magic::Sampler, id, m_samplers[id - 1].generation, mem);
}

std::optional<SamplerBuilderPod> DirectNvnRuntime::SamplerGetParams(
    u64 sampler_vaddr, const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(sampler_vaddr, Magic::Sampler, mem);
    if (!hdr || hdr->id > m_samplers.size()) {
        return std::nullopt;
    }
    const auto& s = m_samplers[hdr->id - 1];
    if (!s.alive || s.generation != hdr->generation) {
        return std::nullopt;
    }
    return s.params;
}

bool DirectNvnRuntime::EventInitialize(u64 event_vaddr, const EventBuilderPod& builder,
                                       GuestMemoryView& mem) {
    std::scoped_lock lock{m_work_mutex};
    if (builder.pool_vaddr != 0 && !ReadAndVerifyHeader(builder.pool_vaddr, Magic::MemoryPool, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_events, m_next_generation);
    auto& ev = m_events[id - 1];
    ev.pool_vaddr = builder.pool_vaddr;
    ev.offset = builder.offset;
    ev.value = 0;
    return WriteHeader(event_vaddr, Magic::Event, id, ev.generation, mem);
}

std::shared_ptr<const RecordedCommandList> DirectNvnRuntime::DropList(NvnCommandHandle handle) {
    const auto it = m_recorded_lists.find(handle);
    if (it == m_recorded_lists.end()) {
        return nullptr;
    }
    auto list = std::move(it->second);
    list->dropped = true;
    m_recorded_lists.erase(it);
    return list;
}

std::shared_ptr<const RecordedCommandList> DirectNvnRuntime::FindList(
    NvnCommandHandle handle) const {
    std::scoped_lock lock{m_lists_mutex};
    const auto it = m_recorded_lists.find(handle);
    return it != m_recorded_lists.end() ? it->second : nullptr;
}

void DirectNvnRuntime::FinalizeCommandHandle(NvnCommandHandle handle) {
    std::shared_ptr<const RecordedCommandList> dropped;
    std::scoped_lock lock{m_lists_mutex};
    dropped = DropList(handle);
}

void DirectNvnRuntime::EventFinalize(u64 event_vaddr, GuestMemoryView& mem) {
    const ReplayOwner owner{*this, mem};
    const u64 storage = EventGetStorage(event_vaddr, mem);
    std::unique_lock lock{m_work_mutex};
    m_cpu_event_storage.erase(storage);
    ++m_cpu_signals;
    const auto hdr = ReadAndVerifyHeader(event_vaddr, Magic::Event, mem);
    if (hdr && hdr->id <= m_events.size() && m_events[hdr->id - 1].generation == hdr->generation) {
        m_events[hdr->id - 1].alive = false;
        ClearHeader(event_vaddr, mem);
        lock.unlock();
        RunHeldWork(false, mem);
    }
}

u64 DirectNvnRuntime::EventGetStorage(u64 event_vaddr, const GuestMemoryView& mem) const {
    std::unique_lock lock{m_work_mutex};
    const auto hdr = ReadAndVerifyHeader(event_vaddr, Magic::Event, mem);
    if (!hdr || hdr->id > m_events.size()) {
        return 0;
    }
    const EventEntry ev = m_events[hdr->id - 1];
    lock.unlock();
    if (!ev.alive || ev.generation != hdr->generation) {
        return 0;
    }
    const auto pool = ReadAndVerifyHeader(ev.pool_vaddr, Magic::MemoryPool, mem);
    std::shared_lock pools{m_pools_mutex};
    if (!pool || pool->id > m_pools.size() || ev.offset < 0) {
        return 0;
    }
    const auto& entry = m_pools[pool->id - 1];
    const u64 offset = static_cast<u64>(ev.offset);
    if (!entry.alive || entry.guest_vaddr == 0 || entry.size < sizeof(u32) ||
        offset > entry.size - sizeof(u32)) {
        return 0;
    }
    return entry.guest_vaddr + offset;
}

void DirectNvnRuntime::EventSignal(u64 event_vaddr, u32 value, GuestMemoryView& mem) {
    if (const u64 vaddr = EventGetStorage(event_vaddr, mem)) {
        {
            std::scoped_lock lock{m_work_mutex};
            m_cpu_event_storage.insert(vaddr);
            mem.Write(vaddr, value);
            ++m_cpu_signals;
            m_work_changed.notify_all();
        }
        if (!m_replay_thread.joinable()) {
            const ReplayOwner owner{*this, mem};
            RunHeldWork(false, mem);
        }
    }
}

bool DirectNvnRuntime::WaitsForCpu(std::span<const NvnCommandHandle> handles,
                                   const GuestMemoryView& mem) const {
    if (m_cpu_event_storage.empty()) {
        return false;
    }
    std::unordered_map<u64, u32> values; // written by earlier commands of this submission
    const auto scan = [&](const auto& self, const RecordedCommandList* list, u32 depth) -> bool {
        if (list == nullptr || !list->has_events || list->dropped || depth > kMaxCallDepth) {
            return false;
        }
        for (const auto& token : list->tokens) {
            if (const auto* call = std::get_if<CmdCallCommands>(&token)) {
                for (const auto& called : call->lists) {
                    if (self(self, called.get(), depth + 1)) {
                        return true;
                    }
                }
            } else if (const auto* write = std::get_if<CmdWriteMemory>(&token)) {
                values[write->guest_vaddr] = write->value;
            } else if (const auto* wait = std::get_if<CmdWaitEvent>(&token);
                       wait != nullptr && m_cpu_event_storage.contains(wait->guest_vaddr)) {
                u32 current = wait->value;
                if (const auto value = values.find(wait->guest_vaddr); value != values.end()) {
                    current = value->second;
                } else {
                    mem.Read(wait->guest_vaddr, current);
                }
                if (wait->at_least ? static_cast<s32>(current - wait->value) < 0
                                   : current != wait->value) {
                    return true;
                }
            }
        }
        return false;
    };
    return std::ranges::any_of(
        handles, [&](NvnCommandHandle h) { return scan(scan, FindList(h).get(), 0); });
}

bool DirectNvnRuntime::FrontWaitsForCpu(const GuestMemoryView& mem) {
    auto& work = m_held_work.front();
    if (std::exchange(work.checked_signals, m_cpu_signals) != m_cpu_signals) {
        work.waits = WaitsForCpu(work.handles, mem);
    }
    return work.waits;
}

void DirectNvnRuntime::AddWork(HeldWork work, bool force, GuestMemoryView& mem) {
    {
        std::scoped_lock lock{m_work_mutex};
        m_unfinished_presents += work.window_vaddr != 0;
        m_queued_presents += work.window_vaddr != 0;
        m_held_work.push_back(std::move(work));
        m_work_changed.notify_all();
    }
    if (!m_replay_thread.joinable()) {
        const ReplayOwner owner{*this, mem};
        RunHeldWork(force, mem);
    }
}

void DirectNvnRuntime::RunHeldWork(bool force, GuestMemoryView& mem, u64 until_sync) {
    std::unique_lock lock{m_work_mutex};
    while (!m_held_work.empty()) {
        if (FrontWaitsForCpu(mem)) {
            if (!force) {
                return;
            }
            LOG_WARNING(Render_Vulkan, "DirectNVN: ran a submission before its CPU event signal");
        }
        const HeldWork work = std::move(m_held_work.front());
        m_held_work.pop_front();
        if (work.sync_vaddr != 0) {
            ExecuteFenceSync(work.queue_vaddr, work.sync_vaddr, mem);
            m_work_changed.notify_all();
            force = force && work.sync_vaddr != until_sync;
            continue;
        }
        lock.unlock();
        if (work.window_vaddr != 0) {
            SCOPE_EXIT {
                std::scoped_lock present_lock{m_work_mutex};
                --m_unfinished_presents;
                m_work_changed.notify_all();
            };
            ExecutePresent(work.queue_vaddr, work.window_vaddr, work.texture_index, mem);
        } else {
            ExecuteSubmission(work.queue_vaddr, work.handles, mem);
        }
        lock.lock();
    }
}

bool DirectNvnRuntime::ProgramInitializeFromBuilder(u64 program_vaddr,
                                                    const ProgramBuilderPod& builder,
                                                    GuestMemoryView& mem) {
    if (!ProgramInitialize(program_vaddr, builder.device_vaddr, mem)) {
        return false;
    }
    if (builder.count > 0 && builder.count <= 8 && builder.shaders_vaddr != 0) {
        std::vector<ShaderDataGuest> stages(builder.count);
        if (!mem.ReadBytes(builder.shaders_vaddr, stages.data(),
                           stages.size() * sizeof(ShaderDataGuest))) {
            return false;
        }
        return ProgramSetShaders(program_vaddr, static_cast<s32>(stages.size()), stages, mem);
    }
    return true;
}

u64 DirectNvnRuntime::CommandBufferGetCommandMemoryUsed(u64 cmd_vaddr,
                                                        const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return 0;
    }
    const auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (!cb.alive || cb.generation != hdr->generation) {
        return 0;
    }
    return cb.command_mem_used;
}

u64 DirectNvnRuntime::CommandBufferGetControlMemoryUsed(u64 cmd_vaddr,
                                                        const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return 0;
    }
    const auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (!cb.alive || cb.generation != hdr->generation) {
        return 0;
    }
    return cb.control_mem_used;
}

void DirectNvnRuntime::SamplerFinalize(u64 sampler_vaddr, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(sampler_vaddr, Magic::Sampler, mem);
    if (!hdr || hdr->id > m_samplers.size()) {
        return;
    }
    auto& s = m_samplers[hdr->id - 1];
    if (!s.alive || s.generation != hdr->generation) {
        return;
    }
    s.alive = false;
    ClearHeader(sampler_vaddr, mem);
}

bool DirectNvnRuntime::TexturePoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64 offset,
                                             s32 num_descriptors, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    if (num_descriptors <= 0 || num_descriptors > 1048576) { // texture ids are 20 bits
        return false;
    }
    if (mem_pool_vaddr != 0 && !ReadAndVerifyHeader(mem_pool_vaddr, Magic::MemoryPool, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_texture_pools, m_next_generation);
    auto& tp = m_texture_pools[id - 1];
    tp.slots.assign(static_cast<std::size_t>(num_descriptors), {});
    tp.info = {mem_pool_vaddr, offset, static_cast<u32>(num_descriptors)};
    return WriteHeader(pool_vaddr, Magic::TexturePool, id, tp.generation, mem);
}

void DirectNvnRuntime::TexturePoolFinalize(u64 pool_vaddr, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::TexturePool, mem);
    if (!hdr || hdr->id > m_texture_pools.size()) {
        return;
    }
    auto& tp = m_texture_pools[hdr->id - 1];
    if (tp.alive && tp.generation == hdr->generation) {
        tp.slots.clear();
        tp.alive = false;
        ClearHeader(pool_vaddr, mem);
    }
}

void DirectNvnRuntime::TexturePoolRegisterTexture(u64 pool_vaddr, s32 slot_id, u64 texture_vaddr,
                                                  const GuestMemoryView& mem,
                                                  const TextureViewPod& view) {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::TexturePool, mem);
    if (!hdr || hdr->id > m_texture_pools.size() || slot_id < 0) {
        return;
    }
    const auto& tp = m_texture_pools[hdr->id - 1];
    if (!tp.alive || tp.generation != hdr->generation ||
        static_cast<std::size_t>(slot_id) >= tp.slots.size()) {
        return;
    }
    if (auto tid = ResolveTextureId(texture_vaddr, mem)) {
        std::scoped_lock lock{m_texture_changes_mutex};
        m_new_slots.push_back({hdr->id,
                               tp.generation,
                               static_cast<std::size_t>(slot_id),
                               {*tid, m_textures[*tid - 1].generation, view}});
    }
}

DirectNvnRuntime::TexturePoolInfo DirectNvnRuntime::TexturePoolGetInfo(
    u64 pool_vaddr, const GuestMemoryView& mem) const {
    const auto id = ResolveTexturePoolId(pool_vaddr, mem);
    return id ? m_texture_pools[*id - 1].info : TexturePoolInfo{};
}

bool DirectNvnRuntime::SamplerPoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64,
                                             s32 num_descriptors, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    if (num_descriptors <= 0 || num_descriptors > 4096) {
        return false;
    }
    if (mem_pool_vaddr != 0 && !ReadAndVerifyHeader(mem_pool_vaddr, Magic::MemoryPool, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_sampler_pools, m_next_generation);
    auto& sp = m_sampler_pools[id - 1];
    sp.slots.assign(static_cast<std::size_t>(num_descriptors), 0);
    return WriteHeader(pool_vaddr, Magic::SamplerPool, id, sp.generation, mem);
}

void DirectNvnRuntime::SamplerPoolFinalize(u64 pool_vaddr, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::SamplerPool, mem);
    if (!hdr || hdr->id > m_sampler_pools.size()) {
        return;
    }
    auto& sp = m_sampler_pools[hdr->id - 1];
    if (sp.alive && sp.generation == hdr->generation) {
        sp.slots.clear();
        sp.alive = false;
        ClearHeader(pool_vaddr, mem);
    }
}

void DirectNvnRuntime::SamplerPoolRegisterSampler(u64 pool_vaddr, s32 slot_id, u64 sampler_vaddr,
                                                  const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::SamplerPool, mem);
    if (!hdr || hdr->id > m_sampler_pools.size() || slot_id < 0) {
        return;
    }
    auto& sp = m_sampler_pools[hdr->id - 1];
    if (!sp.alive || sp.generation != hdr->generation ||
        static_cast<std::size_t>(slot_id) >= sp.slots.size()) {
        return;
    }
    if (auto sid = ResolveSamplerId(sampler_vaddr, mem)) {
        sp.slots[static_cast<std::size_t>(slot_id)] = *sid;
    }
}

bool DirectNvnRuntime::WindowInitialize(u64 window_vaddr, const WindowBuilderPod& builder,
                                        GuestMemoryView& mem) {
    if (builder.num_textures == 0 || builder.num_textures > 8 ||
        builder.textures_array_vaddr == 0) {
        return false;
    }
    std::vector<u32> tex_ids;
    tex_ids.reserve(builder.num_textures);
    for (u32 i = 0; i < builder.num_textures; ++i) {
        u64 tex_ptr = 0;
        if (!mem.Read(builder.textures_array_vaddr + i * sizeof(u64), tex_ptr)) {
            return false;
        }
        auto tid = ResolveTextureId(tex_ptr, mem);
        if (!tid) {
            return false;
        }
        tex_ids.push_back(*tid);
    }
    const u32 id = AllocateSlot(m_windows, m_next_generation);
    auto& win = m_windows[id - 1];
    win.texture_ids = std::move(tex_ids);
    win.slot_last_present.assign(win.texture_ids.size(), {});
    win.num_active = static_cast<u32>(win.texture_ids.size());
    win.next_acquire_slot = 0;
    win.present_interval = static_cast<s32>(builder.present_interval);
    return WriteHeader(window_vaddr, Magic::Window, id, win.generation, mem);
}

void DirectNvnRuntime::WindowFinalize(u64 window_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (!hdr || hdr->id > m_windows.size()) {
        return;
    }
    auto& win = m_windows[hdr->id - 1];
    if (win.alive && win.generation == hdr->generation) {
        win.alive = false;
        ClearHeader(window_vaddr, mem);
    }
}

void DirectNvnRuntime::WindowSetCrop(u64 window_vaddr, s32 x, s32 y, s32 w, s32 h,
                                     const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (!hdr || hdr->id > m_windows.size()) {
        return;
    }
    auto& win = m_windows[hdr->id - 1];
    if (win.alive && win.generation == hdr->generation) {
        win.crop_x = x;
        win.crop_y = y;
        win.crop_w = w;
        win.crop_h = h;
    }
}

void DirectNvnRuntime::WindowSetPresentInterval(u64 window_vaddr, s32 interval,
                                                const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (hdr && hdr->id <= m_windows.size() && m_windows[hdr->id - 1].alive && interval >= 0) {
        m_windows[hdr->id - 1].present_interval = interval;
    }
}

void DirectNvnRuntime::WindowSetNumActiveTextures(u64 window_vaddr, s32 count,
                                                  const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (hdr && hdr->id <= m_windows.size() && m_windows[hdr->id - 1].alive && count > 0) {
        auto& win = m_windows[hdr->id - 1];
        win.num_active = std::min(static_cast<u32>(count), static_cast<u32>(win.texture_ids.size()));
        win.next_acquire_slot = 0;
    }
}

s32 DirectNvnRuntime::WindowGetPresentInterval(u64 window_vaddr,
                                               const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (!hdr || hdr->id > m_windows.size()) {
        return 1;
    }
    const auto& win = m_windows[hdr->id - 1];
    return (win.alive && win.generation == hdr->generation) ? win.present_interval : 1;
}

WindowAcquireTextureResult DirectNvnRuntime::WindowAcquireTexture(u64 window_vaddr, u64 sync_vaddr,
                                                                  s32& out_index,
                                                                  GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (!hdr || hdr->id > m_windows.size()) {
        return WindowAcquireTextureResult::NativeError;
    }
    auto& win = m_windows[hdr->id - 1];
    if (!win.alive || win.generation != hdr->generation || win.texture_ids.empty()) {
        return WindowAcquireTextureResult::NativeError;
    }
    const u32 slot_count = win.num_active;
    const u32 slot = win.next_acquire_slot % slot_count;
    win.next_acquire_slot = (slot + 1) % slot_count;
    out_index = static_cast<s32>(slot);

    std::unique_lock work_lock{m_work_mutex};
    const bool queued = std::ranges::any_of(m_held_work, [&](const HeldWork& work) {
        return work.window_vaddr == window_vaddr && work.texture_index == out_index;
    });
    work_lock.unlock();
    if (queued) {
        RunHeldWork(true, mem); // the image is free only after its present
    }
    if (sync_vaddr != 0) {
        if (auto shdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem)) {
            if (shdr->id <= m_syncs.size() && m_syncs[shdr->id - 1].alive) {
                std::scoped_lock lock{m_work_mutex};
                auto& s = m_syncs[shdr->id - 1];
                const auto& present = win.slot_last_present[slot];
                s.queue_id = present.queue_id;
                s.queue_generation = present.queue_generation;
                s.tick = present.tick;
                s.signaled = true;
            }
        }
    }
    return WindowAcquireTextureResult::Success;
}

void DirectNvnRuntime::QueuePresentTexture(u64 queue_vaddr, u64 window_vaddr, s32 texture_index,
                                           GuestMemoryView& mem) {
    if (window_vaddr == 0) {
        return;
    }
    if (m_replay_thread.joinable()) {
        // One frame in the queue is enough, more would only add delay.
        std::unique_lock lock{m_work_mutex};
        m_work_changed.wait(lock, [&] { return m_unfinished_presents == 0 || IsReplayIdle(mem); });
    }
    AddWork({.queue_vaddr = queue_vaddr, .window_vaddr = window_vaddr, .texture_index = texture_index},
            true, mem);
    const auto hdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (m_present_callback && hdr && hdr->id <= m_windows.size() &&
        m_windows[hdr->id - 1].present_interval > 0) {
        constexpr std::chrono::nanoseconds kVsync{16'666'667};
        const auto present_time = std::max(m_next_vsync, std::chrono::steady_clock::now());
        m_present_time = present_time;
        m_next_vsync = present_time + kVsync * m_windows[hdr->id - 1].present_interval;
    }
}

void DirectNvnRuntime::ExecutePresent(u64 queue_vaddr, u64 window_vaddr, s32 texture_index,
                                      GuestMemoryView& mem) {
    const auto qhdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    const auto whdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (!qhdr || !whdr || qhdr->id > m_queues.size() || whdr->id > m_windows.size()) {
        return;
    }
    auto& q = m_queues[qhdr->id - 1];
    auto& win = m_windows[whdr->id - 1];
    if (!q.alive || q.generation != qhdr->generation || !win.alive ||
        win.generation != whdr->generation || texture_index < 0 ||
        static_cast<std::size_t>(texture_index) >= win.texture_ids.size()) {
        return;
    }
    const u32 tid = win.texture_ids[static_cast<std::size_t>(texture_index)];
    auto* const live = ReplayTexture(tid);
    if (live == nullptr) {
        return;
    }
    auto& tex = *live;
    if (m_present_callback) {
        auto cmd_alloc = AllocateCommandBuffer();
        vk::CommandBuffer cmd(cmd_alloc.get(), m_device.GetDispatchLoader());
        cmd.Begin({
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo = nullptr,
        });
        TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        cmd.End();
        auto fence = m_device.GetLogical().CreateFence({
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
        });
        const VkCommandBuffer raw_cmd = cmd_alloc.get();
        const VkSubmitInfo submit_info{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .pNext = nullptr,
            .waitSemaphoreCount = 0,
            .pWaitSemaphores = nullptr,
            .pWaitDstStageMask = nullptr,
            .commandBufferCount = 1,
            .pCommandBuffers = &raw_cmd,
            .signalSemaphoreCount = 0,
            .pSignalSemaphores = nullptr,
        };
        const u64 layout_tick = BeginTick();
        SCOPE_EXIT {
            AbandonTick(); // nothing to do once it is in flight
        };
        SubmitGraphicsQueue(submit_info, *fence);
        AddInFlight(q, SubmittedBatch{
            .tick = layout_tick,
            .fence = std::make_shared<vk::Fence>(std::move(fence)),
            .cmdbuf_alloc = std::move(cmd_alloc),
            .transient_buffers = {},
        });

        // The frontend copies the image on the same queue, so the GPU keeps the order without a CPU
        // wait. An empty submission after it tells when the copy is done with the image.
        m_present_callback(*tex.gpu->image, *tex.gpu->image_view, tex.vk_format, tex.width, tex.height);
        auto copy_fence = m_device.GetLogical().CreateFence({
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
        });
        const u64 present_tick = BeginTick();
        SubmitGraphicsQueue({.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO}, *copy_fence);
        AddInFlight(q, SubmittedBatch{
            .tick = present_tick,
            .fence = std::make_shared<vk::Fence>(std::move(copy_fence)),
            .cmdbuf_alloc = {nullptr, CommandBufferDeleter{}},
            .transient_buffers = {},
        });
        PollQueueCompletions(q);
        win.slot_last_present[static_cast<std::size_t>(texture_index)] = {
            qhdr->id, qhdr->generation, present_tick};
        m_stats.direct_presents++;
        SCOPE_EXIT {
            ReleaseFinalizedTextures(); // the frame dump below still reads the texture
        };
        if (m_stats.direct_presents == 1 || m_stats.direct_presents == 10 ||
            (m_stats.direct_presents % 60) == 0) {
            LOG_INFO(Render_Vulkan,
                     "DirectNVN: presented live frame #{} ({}x{}, submits={}, draws={}, "
                     "pipelines={})",
                     m_stats.direct_presents, tex.width, tex.height, m_stats.direct_submits,
                     m_stats.direct_draws, m_stats.pipelines_created);
        }
        if (m_stats.direct_presents % 120 == 0) {
            if (const char* dump_path = std::getenv("DEKUBI_DIRECT_NVN_DUMP_FRAME");
                dump_path != nullptr && dump_path[0] != '\0') {
                const u64 bpp = BytesPerPixel(tex.format);
                const u64 byte_size = static_cast<u64>(tex.width) * tex.height * bpp;
                if (bpp == 4 && byte_size > 0 && byte_size <= 64ULL * 1024ULL * 1024ULL) {
                    vk::Buffer rb = m_memory_allocator.CreateBuffer(
                        {
                            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                            .pNext = nullptr,
                            .flags = 0,
                            .size = byte_size,
                            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                            .queueFamilyIndexCount = 0,
                            .pQueueFamilyIndices = nullptr,
                        },
                        Vulkan::MemoryUsage::Download);
                    auto dcmd_alloc = AllocateCommandBuffer();
                    vk::CommandBuffer dcmd(dcmd_alloc.get(), m_device.GetDispatchLoader());
                    dcmd.Begin({
                        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                        .pNext = nullptr,
                        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                        .pInheritanceInfo = nullptr,
                    });
                    TransitionTextureLayout(dcmd, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                    const VkBufferImageCopy region{
                        .bufferOffset = 0,
                        .bufferRowLength = 0,
                        .bufferImageHeight = 0,
                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .imageOffset = {0, 0, 0},
                        .imageExtent = {tex.width, tex.height, 1},
                    };
                    dcmd.CopyImageToBuffer(*tex.gpu->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *rb,
                                           region);
                    TransitionTextureLayout(dcmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    dcmd.End();
                    auto dfence = m_device.GetLogical().CreateFence({
                        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                        .pNext = nullptr,
                        .flags = 0,
                    });
                    const VkCommandBuffer raw_dcmd = dcmd_alloc.get();
                    const VkSubmitInfo dsubmit{
                        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                        .pNext = nullptr,
                        .waitSemaphoreCount = 0,
                        .pWaitSemaphores = nullptr,
                        .pWaitDstStageMask = nullptr,
                        .commandBufferCount = 1,
                        .pCommandBuffers = &raw_dcmd,
                        .signalSemaphoreCount = 0,
                        .pSignalSemaphores = nullptr,
                    };
                    SubmitGraphicsQueue(dsubmit, *dfence);
                    dfence.Wait();
                    rb.Invalidate();
                    const auto mapped = rb.Mapped();
                    if (mapped.size() >= byte_size) {
                        u64 non_black = 0;
                        u64 sum_r = 0, sum_g = 0, sum_b = 0;
                        const bool is_bgra =
                            (tex.format == Format::BGRA8 || tex.format == Format::BGRA8_SRGB);
                        std::ofstream ofs(dump_path, std::ios::binary);
                        if (ofs) {
                            ofs << "P6\n" << tex.width << " " << tex.height << "\n255\n";
                        }
                        std::vector<u8> rgb_row(static_cast<std::size_t>(tex.width) * 3);
                        for (u32 y = 0; y < tex.height; ++y) {
                            for (u32 x = 0; x < tex.width; ++x) {
                                const std::size_t off =
                                    (static_cast<std::size_t>(y) * tex.width + x) * 4;
                                const u8 r = mapped[off + (is_bgra ? 2 : 0)];
                                const u8 g = mapped[off + 1];
                                const u8 b = mapped[off + (is_bgra ? 0 : 2)];
                                if (r > 2 || g > 2 || b > 2) {
                                    ++non_black;
                                }
                                sum_r += r;
                                sum_g += g;
                                sum_b += b;
                                rgb_row[x * 3 + 0] = r;
                                rgb_row[x * 3 + 1] = g;
                                rgb_row[x * 3 + 2] = b;
                            }
                            if (ofs) {
                                ofs.write(reinterpret_cast<const char*>(rgb_row.data()),
                                          static_cast<std::streamsize>(rgb_row.size()));
                            }
                        }
                        const u64 total_px = static_cast<u64>(tex.width) * tex.height;
                        const std::size_t mid =
                            (static_cast<std::size_t>(tex.height / 2) * tex.width + tex.width / 2) *
                            4;
                        LOG_INFO(Render_Vulkan,
                                 "DirectNVN [FRAME-DUMP #{}]: {}x{} fmt={} non_black={}/{} "
                                 "avg_rgb=({},{},{}) center_rgb=({},{},{}) saved='{}'",
                                 m_stats.direct_presents, tex.width, tex.height,
                                 static_cast<u32>(tex.format), non_black, total_px,
                                 sum_r / total_px, sum_g / total_px, sum_b / total_px,
                                 mapped[mid + (is_bgra ? 2 : 0)], mapped[mid + 1],
                                 mapped[mid + (is_bgra ? 0 : 2)], dump_path);
                    }
                }
            }
        }
        return;
    }

    const u64 byte_size = static_cast<u64>(tex.width) * tex.height * BytesPerPixel(tex.format);

    vk::Buffer readback = m_memory_allocator.CreateBuffer(
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = byte_size,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        },
        Vulkan::MemoryUsage::Download);

    auto cmd_alloc = AllocateCommandBuffer();
    vk::CommandBuffer cmd(cmd_alloc.get(), m_device.GetDispatchLoader());
    cmd.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });
    TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkBufferImageCopy region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {tex.width, tex.height, 1},
    };
    cmd.CopyImageToBuffer(*tex.gpu->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *readback, region);
    cmd.End();

    auto fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc.get();
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 0,
        .pWaitSemaphores = nullptr,
        .pWaitDstStageMask = nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &raw_cmd,
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    SubmitGraphicsQueue(submit_info, *fence);
    fence.Wait();

    readback.Invalidate();
    const auto mapped = readback.Mapped();
    win.last_presented_width = tex.width;
    win.last_presented_height = tex.height;
    win.last_presented_rgba.resize(byte_size);
    if (mapped.size() >= byte_size) {
        std::memcpy(win.last_presented_rgba.data(), mapped.data(), byte_size);
    }

    const u64 present_tick = BeginTick();
    AbandonTick(); // the GPU is done with it already
    q.last_submitted_tick = present_tick;
    PollQueueCompletions(q);
    if (q.in_flight.empty()) {
        q.completed_tick = std::max(q.completed_tick, present_tick);
    }
    win.slot_last_present[static_cast<std::size_t>(texture_index)] = {
        qhdr->id, qhdr->generation, present_tick};
    m_stats.direct_presents++;
    ReleaseFinalizedTextures();
}

bool DirectNvnRuntime::ReadLastPresentedPixels(u64 window_vaddr, const GuestMemoryView& mem,
                                               std::vector<u8>& out_rgba, u32& out_width,
                                               u32& out_height) const {
    const auto whdr = ReadAndVerifyHeader(window_vaddr, Magic::Window, mem);
    if (!whdr || whdr->id > m_windows.size()) {
        return false;
    }
    const auto& win = m_windows[whdr->id - 1];
    if (!win.alive || win.generation != whdr->generation || win.last_presented_rgba.empty()) {
        return false;
    }
    out_rgba = win.last_presented_rgba;
    out_width = win.last_presented_width;
    out_height = win.last_presented_height;
    return true;
}

// --- Programs ---

bool DirectNvnRuntime::ProgramInitialize(u64 program_vaddr, u64 device_vaddr,
                                         GuestMemoryView& mem) {
    const auto device = ReadAndVerifyHeader(device_vaddr, Magic::Device, mem);
    if (device_vaddr != 0 && !device) {
        return false;
    }
    const u32 id = AllocateSlot(m_programs, m_next_generation);
    m_programs[id - 1].device_id = device ? device->id : 0;
    return WriteHeader(program_vaddr, Magic::Program, id, m_programs[id - 1].generation, mem);
}

void DirectNvnRuntime::ProgramFinalize(u64 program_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(program_vaddr, Magic::Program, mem);
    if (!hdr || hdr->id > m_programs.size()) {
        return;
    }
    auto& prog = m_programs[hdr->id - 1];
    if (!prog.alive || prog.generation != hdr->generation) {
        return;
    }
    for (auto* spirv : {&prog.vs_spirv, &prog.fs_spirv, &prog.cs_spirv, &prog.ts_spirv,
                        &prog.ms_spirv}) {
        spirv->reset();
    }
    if (prog.reflected_pipeline_layout) {
        DeferredResource def{};
        def.retired_tick = m_global_submitted_tick;
        def.pipeline_layout = std::move(prog.reflected_pipeline_layout);
        m_deferred_destruction.push_back(std::move(def));
    }
    if (prog.reflected_dsl) {
        DeferredResource def{};
        def.retired_tick = m_global_submitted_tick;
        def.descriptor_set_layout = std::move(prog.reflected_dsl);
        m_deferred_destruction.push_back(std::move(def));
    }
    prog.reflected_bindings.clear();
    prog.alive = false;
    ClearHeader(program_vaddr, mem);
}

bool DirectNvnRuntime::ProgramSetShaders(u64 program_vaddr, s32 count,
                                         std::span<const ShaderDataGuest> stages,
                                         const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(program_vaddr, Magic::Program, mem);
    if (!hdr || hdr->id > m_programs.size() || count <= 0 ||
        static_cast<std::size_t>(count) > stages.size()) {
        return false;
    }
    auto& prog = m_programs[hdr->id - 1];
    if (!prog.alive || prog.generation != hdr->generation) {
        return false;
    }
    prog.stages.assign(stages.begin(), stages.begin() + count);
    prog.controls.assign(prog.stages.size(), {});
    if (Settings::CurrentProgramIsSwitch2()) {
        for (std::size_t i = 0; i < prog.stages.size(); ++i) {
            if (!mem.Read(prog.stages[i].control_vaddr, prog.controls[i])) {
                prog.stages.clear(); // not a GLSLC program
                break;
            }
        }
    } else {
        prog.stages.clear();
    }
    prog.live_translations = 0;
    prog.pointers.clear();
    prog.null_constants.clear();
    prog.integer_slots.clear();
    prog.vertex_inputs = {};
    prog.used_vertex_inputs = 0;
    return TranslateProgram(prog, stages.first(static_cast<std::size_t>(count)), mem, nullptr);
}

bool DirectNvnRuntime::TranslateProgram(ProgramEntry& prog, std::span<const ShaderDataGuest> stages,
                                        const GuestMemoryView& mem, const LiveBindings* live) {
    prog.needs_live_bindings = false;
    SharedSpirv staged_vs;
    SharedSpirv staged_fs;
    SharedSpirv staged_cs;
    SharedSpirv staged_ts;
    SharedSpirv staged_ms;
    u64 staged_vs_hash = 0;
    u64 staged_fs_hash = 0;
    u64 staged_cs_hash = 0;
    Shader::Backend::Bindings shared_bindings{};
    std::vector<ReflectedBinding> combined_reflected;
    // Switch 2 control sections name the stage (0x54) and the constants after the code (0x3c size,
    // 0x40 offset). The fragment stage goes last: it needs to know what the others write.
    const bool is_switch2 = Settings::CurrentProgramIsSwitch2();
    ComputeConstantsLayout compute_constants{};
    const auto control_stage = [&](const ShaderDataGuest& sd) {
        u32 magic = 0;
        u32 word = 0;
        const bool known = is_switch2 && mem.Read(sd.control_vaddr, magic) &&
                           magic == kNvnGlslcControlMagic && mem.Read(sd.control_vaddr + 0x54, word);
        return known ? static_cast<ShaderStage>(word >> 16) : ShaderStage::Vertex;
    };
    std::vector<ShaderDataGuest> ordered(stages.begin(), stages.end());
    std::ranges::stable_partition(ordered, [&](const ShaderDataGuest& sd) {
        return control_stage(sd) != ShaderStage::Fragment;
    });
    ShaderTranslationResult previous{};
    for (const auto& sd : ordered) {
        DirectSpirvShaderHeader shdr{};
        if (sd.control_vaddr == 0 || !mem.Read(sd.control_vaddr, shdr)) {
            LOG_ERROR(Render_Vulkan, "DirectNVN: failed to read shader control at {:#x}",
                      sd.control_vaddr);
            return false;
        }
        std::vector<u32> words;
        if (shdr.magic == kDirectSpirvMagic) {
            constexpr u32 kMaxSpirvBytes = 16U * 1024U * 1024U;
            if (shdr.byte_size == 0 || (shdr.byte_size % 4) != 0 ||
                shdr.byte_size > kMaxSpirvBytes) {
                return false;
            }
            const u64 spv_src = shdr.spirv_vaddr != 0 ? shdr.spirv_vaddr : sd.data;
            if (spv_src == 0) {
                return false;
            }
            words.resize(shdr.byte_size / 4);
            if (!mem.ReadBytes(spv_src, words.data(), shdr.byte_size)) {
                return false;
            }
            const std::string problem = Vulkan::FindSpirvIdProblem(words);
            if (!problem.empty()) {
                LOG_ERROR(Render_Vulkan, "DirectNVN: SPIR-V self-check failed: {}", problem);
                return false;
            }
        } else if (shdr.magic == kMaxwellBinaryMagic || shdr.magic == kAmpereBinaryMagic) {
            constexpr u32 kMaxBinaryBytes = 4U * 1024U * 1024U;
            if (shdr.byte_size == 0 || shdr.byte_size > kMaxBinaryBytes) {
                return false;
            }
            const u64 bin_src = shdr.spirv_vaddr != 0 ? shdr.spirv_vaddr : sd.data;
            if (bin_src == 0) {
                return false;
            }
            std::vector<u8> raw_bin(shdr.byte_size);
            if (!mem.ReadBytes(bin_src, raw_bin.data(), shdr.byte_size)) {
                return false;
            }
            auto translated =
                (shdr.magic == kAmpereBinaryMagic)
                    ? TranslateAmpereBinaryToSpirv(static_cast<ShaderStage>(shdr.stage), raw_bin,
                                                   m_device, {1, 1, 1}, 0, &shared_bindings)
                    : TranslateMaxwellBinaryToSpirv(static_cast<ShaderStage>(shdr.stage), raw_bin,
                                                    m_device, {1, 1, 1}, 0, 0, &shared_bindings);
            if (!translated.ok) {
                LOG_ERROR(Render_Vulkan, "DirectNVN: shader binary translation failed: {}",
                          translated.error);
                return false;
            }
            words = std::move(translated.spirv);
            for (const auto& rb : translated.reflected_bindings) {
                combined_reflected.push_back(rb);
            }
        } else if (shdr.magic == kNvnGlslcControlMagic) {
            // Real Nintendo Switch NVN GLSLC UCodeControl (0x98761234) + UCodeData (0x12345678).
            // The 80-byte Maxwell SPH starts at offset +0x30 inside the GPU shader pool data block,
            // followed immediately by Maxwell SASS machine code at +0x80.
            constexpr u64 kUCodeDataSphOffset = 0x30ULL;
            constexpr u64 kSphSize = 0x50ULL;
            constexpr u64 kMaxGlslcSliceBytes = 512ULL * 1024ULL;
            const auto resolved = LocateGpuAddress(sd.data, kUCodeDataSphOffset + kSphSize);
            if (!resolved) {
                LOG_ERROR(Render_Vulkan,
                          "DirectNVN: GLSLC shader data GPU addr {:#x} not in any memory pool",
                          sd.data);
                return false;
            }
            const auto& pool = m_pools[resolved->pool_id - 1];
            if (pool.guest_vaddr == 0 ||
                resolved->offset > (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
                LOG_ERROR(Render_Vulkan,
                          "DirectNVN: GLSLC shader pool {} has no valid guest CPU backing",
                          resolved->pool_id);
                return false;
            }
            const u64 data_cpu_base = pool.guest_vaddr + resolved->offset;
            u32 data_magic = 0;
            u32 sph_common0 = 0;
            if (!mem.Read(data_cpu_base, data_magic) ||
                !mem.Read(data_cpu_base + kUCodeDataSphOffset, sph_common0)) {
                return false;
            }
            const u64 payload_off = (data_magic == kNvnGlslcDataMagic) ? kUCodeDataSphOffset : 0ULL;
            if (payload_off == 0ULL) {
                mem.Read(data_cpu_base, sph_common0);
            }
            const u32 sph_type = sph_common0 & 0x1FU;
            const u32 shader_type = (sph_common0 >> 10) & 0xFU;
            ShaderStage glslc_stage = ShaderStage::Compute;
            if (is_switch2) {
                glslc_stage = control_stage(sd);
                if (glslc_stage > ShaderStage::Mesh) {
                    return false;
                }
            } else if (sph_type == 1U || sph_type == 2U) {
                switch (shader_type) {
                case 1U:
                    glslc_stage = ShaderStage::Vertex;
                    break;
                case 2U:
                    glslc_stage = ShaderStage::TessControl;
                    break;
                case 3U:
                    glslc_stage = ShaderStage::TessEvaluation;
                    break;
                case 4U:
                    glslc_stage = ShaderStage::Geometry;
                    break;
                case 5U:
                    glslc_stage = ShaderStage::Fragment;
                    break;
                default:
                    LOG_WARNING(Render_Vulkan,
                                "DirectNVN: GLSLC shader unknown SPH shader_type={} (common0={:#x})",
                                shader_type, sph_common0);
                    return false;
                }
            }
            if ((glslc_stage == ShaderStage::Task || glslc_stage == ShaderStage::Mesh) &&
                !m_device.IsExtMeshShaderSupported()) {
                RecordUnsupportedCall("mesh program without VK_EXT_mesh_shader");
                return false;
            }
            shdr.stage = static_cast<u32>(glslc_stage);
            // Keep the 0x30-byte UCodeData prefix intact so Maxwell's 32-byte scheduling packet
            // alignment (start_address = 0x30 + 0x50 = 0x80, 0x80 % 32 == 0) matches GPU VA!
            const u64 slice_bytes = (std::min)(resolved->remaining_size, kMaxGlslcSliceBytes);
            std::vector<u8> raw_bin(static_cast<std::size_t>(slice_bytes));
            if (!mem.ReadBytes(data_cpu_base, raw_bin.data(), raw_bin.size())) {
                return false;
            }
            // Switch 2 control sections hold a compute shader's sizes: 0x58 local size (3 words),
            // 0x64 shared memory bytes.
            std::array<u32, 3> workgroup_size{1, 1, 1};
            u32 shared_bytes = 0;
            if (Settings::CurrentProgramIsSwitch2() && glslc_stage == ShaderStage::Compute) {
                constexpr u32 kMaxSharedBytes = 64U * 1024U;
                if (!mem.Read(sd.control_vaddr + 0x58, workgroup_size) ||
                    !mem.Read(sd.control_vaddr + 0x64, shared_bytes) ||
                    shared_bytes > kMaxSharedBytes ||
                    std::ranges::any_of(workgroup_size,
                                        [](u32 size) { return size == 0 || size > 1024U; })) {
                    LOG_WARNING(Render_Vulkan,
                                "DirectNVN: invalid compute control {}x{}x{} shared={:#x}",
                                workgroup_size[0], workgroup_size[1], workgroup_size[2],
                                shared_bytes);
                    return false;
                }
            }
            ShaderLinkInput link{.previous = previous.ok ? &previous : nullptr, .live = live};
            link.vertex_inputs = prog.vertex_inputs;
            link.near_is_negative_w =
                prog.device_id == 0 || prog.device_id > m_devices.size() ||
                m_devices[prog.device_id - 1].depth_mode == DepthMode::NearIsNegativeW;
            if (is_switch2 && glslc_stage == ShaderStage::Compute) {
                std::array<u8, 0xC0> control{};
                if (!mem.ReadBytes(sd.control_vaddr, control.data(), control.size())) {
                    return false;
                }
                link.compute = ComputeConstantsLayout::FromControl(control);
                if (!link.compute.IsConsistent() || link.compute.size > kDriverConstantsSize) {
                    LOG_WARNING(Render_Vulkan,
                                "DirectNVN: compute constants push={} ubo={} ssbo={} tex={} img={} "
                                "do not add up to {:#x}",
                                link.compute.push_dwords, link.compute.uniforms,
                                link.compute.storages, link.compute.textures, link.compute.images,
                                link.compute.size);
                    RecordUnsupportedCall("nvnProgramSetShaders(compute constants)");
                    return false;
                }
                compute_constants = link.compute;
            }
            if (is_switch2 &&
                (glslc_stage == ShaderStage::Task || glslc_stage == ShaderStage::Mesh)) {
                std::array<u8, 0x64> control{};
                if (!mem.ReadBytes(sd.control_vaddr, control.data(), control.size())) {
                    return false;
                }
                const auto registers = MeshRegistersFromControl(control);
                if (!registers) {
                    RecordUnsupportedCall("nvnProgramSetShaders(mesh sizes)");
                    return false;
                }
                link.mesh_registers = *registers;
            }
            std::array<u32, 2> constants{}; // size, offset
            if (is_switch2 && mem.Read(sd.control_vaddr + 0x3C, constants) &&
                constants[1] <= raw_bin.size() && constants[0] <= raw_bin.size() - constants[1]) {
                link.constants = std::span<const u8>(raw_bin).subspan(constants[1], constants[0]);
            }
            auto translated =
                is_switch2
                    ? TranslateSwitch2GlslcAmpereToSpirv(
                          glslc_stage,
                          std::span<const u8>(raw_bin).subspan(
                              static_cast<std::size_t>(payload_off)),
                          m_device, workgroup_size, shared_bytes, &shared_bindings, link)
                    : TranslateMaxwellBinaryToSpirv(glslc_stage, raw_bin, m_device, {1, 1, 1}, 0,
                                                    static_cast<u32>(payload_off),
                                                    &shared_bindings, false, link);
            if (!translated.ok) {
                LOG_WARNING(Render_Vulkan,
                            "DirectNVN: GLSLC {} translation failed (stage={}, data={:#x}): {}",
                            Settings::CurrentProgramIsSwitch2() ? "Switch2-Ampere" : "Maxwell",
                            static_cast<u32>(glslc_stage), sd.data, translated.error);
                RecordUnsupportedCall("nvnProgramSetShaders(glslc-translate-fail)");
                // The shader is valid for the console, and games drop whole layers when it is
                // refused. The program stays without modules, so only its own draws are skipped.
                prog.needs_live_bindings = true;
                return true;
            }
            prog.needs_live_bindings |= translated.needs_live_bindings;
            if (glslc_stage == ShaderStage::Vertex) {
                prog.used_vertex_inputs = 0;
                for (u32 i = 0; i < 32; ++i) {
                    prog.used_vertex_inputs |= u32{translated.info.loads.Generic(i)} << i;
                }
            }
            words = std::move(translated.spirv);
            for (auto& rb : translated.reflected_bindings) {
                if (rb.source == BindingSource::ShaderConstants) {
                    rb.data_address = sd.data + constants[1];
                    rb.data_size = link.constants.size();
                }
                combined_reflected.push_back(rb);
            }
            std::string bindings;
            for (const auto& rb : translated.reflected_bindings) {
                bindings += fmt::format(" {}:{}@c{}+{:#x}x{}", static_cast<u32>(rb.kind), rb.nvn_slot,
                                        rb.cbuf_index, rb.cbuf_offset, rb.descriptor_count);
            }
            LOG_INFO(Render_Vulkan,
                     "DirectNVN: compiled real Switch GLSLC shader (stage={}, spirv_words={}, "
                     "local={}x{}x{}, shared={}, bindings:{})",
                     static_cast<u32>(glslc_stage), words.size(), workgroup_size[0],
                     workgroup_size[1], workgroup_size[2], shared_bytes, bindings);
            previous = std::move(translated);
        } else {
            LOG_WARNING(Render_Vulkan, "DirectNVN: unsupported shader control magic={:#x}",
                        shdr.magic);
            RecordUnsupportedCall("nvnProgramSetShaders(unknown-magic)");
            return false;
        }
        const u64 hash = Common::CityHash64(reinterpret_cast<const char*>(words.data()),
                                            words.size() * sizeof(u32));
        auto& known = m_spirv[hash];
        SharedSpirv spirv = known.lock();
        if (!spirv) {
            words.shrink_to_fit();
            spirv = std::make_shared<const std::vector<u32>>(std::move(words));
            known = spirv;
        }
        switch (static_cast<ShaderStage>(shdr.stage)) {
        case ShaderStage::Vertex:
            staged_vs = std::move(spirv);
            staged_vs_hash = hash;
            break;
        case ShaderStage::Fragment:
            staged_fs = std::move(spirv);
            staged_fs_hash = hash;
            break;
        case ShaderStage::Compute:
            staged_cs = std::move(spirv);
            staged_cs_hash = hash;
            break;
        case ShaderStage::Task:
            staged_ts = std::move(spirv);
            staged_vs_hash ^= std::rotl(hash, 1);
            break;
        case ShaderStage::Mesh:
            staged_ms = std::move(spirv);
            staged_vs_hash ^= hash;
            break;
        default:
            RecordUnsupportedCall("nvnProgramSetShaders(stage)");
            return false;
        }
    }
    if (staged_vs) {
        prog.vs_spirv = std::move(staged_vs);
        prog.vs_hash = staged_vs_hash;
    }
    if (staged_ms) {
        prog.ts_spirv = std::move(staged_ts);
        prog.ms_spirv = std::move(staged_ms);
        prog.vs_hash = staged_vs_hash;
    }
    if (staged_fs) {
        prog.fs_spirv = std::move(staged_fs);
        prog.fs_hash = staged_fs_hash;
    }
    if (staged_cs) {
        prog.cs_spirv = std::move(staged_cs);
        prog.cs_hash = staged_cs_hash;
        prog.compute_constants = compute_constants;
    }
    prog.reflected_bindings = std::move(combined_reflected);
    RebuildProgramReflectedLayouts(prog, m_global_submitted_tick + (live != nullptr ? 1 : 0));
    return true;
}

void DirectNvnRuntime::UploadPackagedTexture(vk::CommandBuffer& cmd, TextureEntry& tex,
                                             GuestMemoryView& mem,
                                             std::vector<vk::Buffer>& transient_buffers) {
    const u32 guest_size = std::exchange(tex.gpu->packaged_size, 0U);
    const FormatBlock block = GetFormatBlock(tex.format);
    const bool is_3d = tex.target == TextureTarget::Target3D;
    u32 astc_width = 0;
    u32 astc_height = 0;
    const bool is_astc = GetAstcBlockDimensions(tex.format, astc_width, astc_height);
    const bool bc3 = is_astc && IsBc3(tex.vk_format);

    const TiledLayout layout =
        GetTiledLayout(block.width, block.height, block.bytes, tex.width, tex.height,
                       is_3d ? tex.depth : 1U, tex.levels, tex.layers > 1,
                       tex.packaged_block_height_log2);
    const u64 layer_size = layout.layer_size;
    const auto host_size = [&](const TiledLayout::Level& level) {
        return is_astc ? DecodedAstcSize(level.width, level.height, level.depth, bc3)
                       : u64{level.blocks_x} * level.blocks_y * level.depth * block.bytes;
    };
    u64 host_layer_size = 0;
    for (const auto& level : layout.levels) {
        host_layer_size += Common::AlignUp(host_size(level), 16);
    }
    std::vector<u8> guest = std::exchange(tex.packaged_data, {});
    const auto* pool = tex.pool_id != 0 && tex.pool_id <= m_pools.size() ? &m_pools[tex.pool_id - 1]
                                                                         : nullptr;
    const bool in_pool = pool != nullptr && pool->alive && pool->guest_vaddr != 0 &&
                         tex.pool_offset <= pool->size &&
                         guest_size <= pool->size - tex.pool_offset;
    if (layer_size * tex.layers != guest_size || (guest.empty() && !in_pool)) {
        LOG_WARNING(Render_Vulkan,
                    "DirectNVN: packaged texture {}x{}x{} format={} levels={} layers={} has size "
                    "{:#x}, computed {:#x}",
                    tex.width, tex.height, tex.depth, static_cast<u32>(tex.format), tex.levels,
                    tex.layers, guest_size, layer_size * tex.layers);
        RecordUnsupportedCall("packaged texture layout");
        return;
    }
    vk::Buffer staging = m_memory_allocator.CreateBuffer(
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = host_layer_size * tex.layers,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        },
        Vulkan::MemoryUsage::Upload);
    auto mapped = staging.Mapped();
    if (mapped.size() < host_layer_size * tex.layers) {
        return;
    }
    if (guest.empty()) {
        guest.resize(guest_size);
        if (!mem.ReadBytes(pool->guest_vaddr + tex.pool_offset, guest.data(), guest.size())) {
            return;
        }
    }
    const bool native_tiling = Settings::CurrentProgramIsSwitch2();
    std::vector<VkBufferImageCopy> copies;
    std::vector<u8> linear;
    u64 next_host_offset = 0;
    for (u32 layer = 0; layer < tex.layers; ++layer) {
        for (u32 i = 0; i < tex.levels; ++i) {
            const auto& level = layout.levels[i];
            const u64 host_offset = next_host_offset;
            next_host_offset += Common::AlignUp(host_size(level), 16);
            const auto source = std::span<const u8>(guest).subspan(
                layer * layer_size + level.offset, level.size);
            const std::span<u8> host{mapped.data() + host_offset, host_size(level)};
            linear.resize(is_astc ? u64{level.blocks_x} * level.blocks_y * level.depth * block.bytes
                                  : 0);
            Tegra::Texture::UnswizzleTexture(is_astc ? std::span<u8>(linear) : host, source,
                                             block.bytes, level.blocks_x, level.blocks_y,
                                             level.depth, level.block_height_log2,
                                             level.block_depth_log2, 1,
                                             native_tiling);
            if (is_astc) {
                DecodeAstc(linear, level.width, level.height, level.depth, astc_width, astc_height,
                           bc3, host);
            }
            copies.push_back({
                .bufferOffset = host_offset,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource = {(tex.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
                                         ? VkImageAspectFlags{VK_IMAGE_ASPECT_DEPTH_BIT}
                                         : tex.aspect,
                                     i, layer, 1},
                .imageOffset = {0, 0, 0},
                .imageExtent = {level.width, level.height, level.depth},
            });
        }
    }
    staging.Flush();
    TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    tex.gpu->gpu_written = false; // these are the CPU's texels
    cmd.CopyBufferToImage(*staging, *tex.gpu->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copies);
    transient_buffers.push_back(std::move(staging));
    m_stats.direct_copies++;
}

void DirectNvnRuntime::UploadLinearTexture(vk::CommandBuffer& cmd, TextureEntry& tex,
                                           GuestMemoryView& mem,
                                           std::vector<vk::Buffer>& transient_buffers) {
    const FormatBlock block = GetFormatBlock(tex.format);
    const u64 size = u64{tex.stride} * Common::DivCeil(tex.height, block.height);
    const auto* pool = tex.pool_id != 0 && tex.pool_id <= m_pools.size() ? &m_pools[tex.pool_id - 1]
                                                                         : nullptr;
    u32 astc_width = 0;
    u32 astc_height = 0;
    if (pool == nullptr || !pool->alive || pool->guest_vaddr == 0 || tex.pool_offset > pool->size ||
        size > pool->size - tex.pool_offset || tex.levels != 1 || tex.layers != 1 ||
        tex.depth != 1 || tex.aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        tex.stride % block.bytes != 0 ||
        tex.stride / block.bytes < Common::DivCeil(tex.width, block.width) ||
        GetAstcBlockDimensions(tex.format, astc_width, astc_height)) {
        RecordUnsupportedCall("linear texture layout");
        return;
    }
    vk::Buffer staging = m_memory_allocator.CreateBuffer(
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = size,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        },
        Vulkan::MemoryUsage::Upload);
    auto mapped = staging.Mapped();
    if (mapped.size() < size ||
        !mem.ReadBytes(pool->guest_vaddr + tex.pool_offset, mapped.data(), size)) {
        return;
    }
    staging.Flush();
    TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    tex.gpu->gpu_written = false;
    cmd.CopyBufferToImage(*staging, *tex.gpu->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VkBufferImageCopy{
                              .bufferOffset = 0,
                              .bufferRowLength = tex.stride / block.bytes * block.width,
                              .bufferImageHeight = 0,
                              .imageSubresource = {tex.aspect, 0, 0, 1},
                              .imageOffset = {0, 0, 0},
                              .imageExtent = {tex.width, tex.height, 1},
                          });
    transient_buffers.push_back(std::move(staging));
    m_stats.direct_copies++;
}

// --- Command Buffers ---

bool DirectNvnRuntime::CommandBufferInitialize(u64 cmd_vaddr, u64 device_vaddr,
                                               GuestMemoryView& mem) {
    if (device_vaddr != 0 && !ReadAndVerifyHeader(device_vaddr, Magic::Device, mem)) {
        return false;
    }
    const u32 generation = m_next_generation++;
    const u32 id = m_cmd_buffers.Add({.generation = generation, .alive = true});
    return id != 0 && WriteHeader(cmd_vaddr, Magic::CommandBuffer, id, generation, mem);
}

void DirectNvnRuntime::CommandBufferFinalize(u64 cmd_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    std::vector<std::shared_ptr<const RecordedCommandList>> dropped;
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (cb.alive && cb.generation == hdr->generation) {
        {
            std::scoped_lock lists{m_lists_mutex};
            for (const NvnCommandHandle h : cb.owned_handles) {
                dropped.push_back(DropList(h));
            }
        }
        cb.owned_handles.clear();
        cb.current_tokens.clear();
        ClearHeader(cmd_vaddr, mem);
        m_cmd_buffers.Remove(hdr->id, hdr->generation); // another thread may take it from here on
    }
}

void DirectNvnRuntime::CommandBufferAddCommandMemory(u64 cmd_vaddr, u64 pool_vaddr, s64 offset,
                                                     u64 size, const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (cb.alive && cb.generation == hdr->generation) {
        const auto phdr = ReadAndVerifyHeader(pool_vaddr, Magic::MemoryPool, mem);
        cb.command_pool_id = phdr ? phdr->id : 0;
        cb.command_chunk_serial = m_next_chunk_serial++;
        cb.command_chunk_offset = static_cast<u64>(offset);
        cb.command_mem_size = size;
        cb.command_mem_used = 0;
        cb.recording_start = 0;
    }
}

void DirectNvnRuntime::CommandBufferAddControlMemory(u64 cmd_vaddr, u64, u64 size,
                                                     const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (cb.alive && cb.generation == hdr->generation) {
        cb.control_mem_size = size;
        cb.control_mem_used = 0;
    }
}

bool DirectNvnRuntime::CommandBufferIsRecording(u64 cmd_vaddr,
                                                const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return false;
    }
    const auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    return cb.alive && cb.generation == hdr->generation && cb.recording;
}

void DirectNvnRuntime::CommandBufferBeginRecording(u64 cmd_vaddr, const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (!cb.alive || cb.generation != hdr->generation) {
        return;
    }
    cb.current_tokens.clear();
    cb.recording_start = cb.command_mem_used;
    cb.recording = true;
}

NvnCommandHandle DirectNvnRuntime::CommandBufferEndRecording(u64 cmd_vaddr,
                                                             const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return 0;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    std::vector<std::shared_ptr<const RecordedCommandList>> dropped; // freed after the locks
    std::scoped_lock recording{m_recording[hdr->id % m_recording.size()]};
    if (!cb.alive || cb.generation != hdr->generation || !cb.recording) {
        return 0;
    }
    cb.recording = false;
    const NvnCommandHandle handle = m_next_command_handle++;
    auto list = std::make_shared<RecordedCommandList>(std::move(cb.current_tokens));
    cb.current_tokens.clear();
    std::vector<CmdCallCommands*> calls;
    for (auto& token : list->tokens) {
        if (auto* call = std::get_if<CmdCallCommands>(&token)) {
            call->lists.reserve(call->handles.size());
            calls.push_back(call);
        } else {
            list->has_events |= std::holds_alternative<CmdWriteMemory>(token) ||
                                std::holds_alternative<CmdWaitEvent>(token);
        }
    }
    std::scoped_lock lock{m_lists_mutex};
    for (auto* call : calls) {
        for (const NvnCommandHandle called : call->handles) {
            const auto it = m_recorded_lists.find(called);
            const bool known =
                it != m_recorded_lists.end() && it->second->call_depth < kMaxCallDepth;
            const auto& found = call->lists.emplace_back(known ? it->second : nullptr);
            if (found) {
                list->has_events |= found->has_events;
                list->call_depth = (std::max)(list->call_depth, found->call_depth + 1);
            }
        }
    }
    m_recorded_lists.emplace(handle, std::move(list));
    if (cb.command_pool_id == 0 || cb.command_mem_size == 0) {
        cb.owned_handles.push_back(handle);
        return handle;
    }
    const u64 start =
        cb.command_chunk_offset + (std::min)(cb.recording_start, cb.command_mem_size - 1);
    const u64 end = (std::max)(start + 1, cb.command_chunk_offset + cb.command_mem_used);
    // Drop the lists this recording wrote over. Lists of the same chunk never overlap for real.
    auto it = m_list_memory.lower_bound({cb.command_pool_id, start});
    while (it != m_list_memory.begin()) {
        const auto prev = std::prev(it);
        if (prev->first.first != cb.command_pool_id || prev->second.end <= start) {
            break;
        }
        it = prev;
    }
    for (; it != m_list_memory.end() && it->first.first == cb.command_pool_id &&
         it->first.second < end;) {
        if (it->second.end > start && it->second.chunk_serial != cb.command_chunk_serial) {
            dropped.push_back(DropList(it->second.handle));
            it = m_list_memory.erase(it);
        } else {
            ++it;
        }
    }
    m_list_memory.emplace(std::pair{cb.command_pool_id, start},
                          ListMemory{end, cb.command_chunk_serial, handle});
    return handle;
}

void DirectNvnRuntime::CommandBufferPushToken(u64 cmd_vaddr, CommandToken token,
                                              const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    std::scoped_lock lock{m_recording[hdr->id % m_recording.size()]};
    if (!cb.alive || cb.generation != hdr->generation || !cb.recording) {
        return;
    }
    u64 bytes = 32;
    if (const auto* update = std::get_if<CmdUpdateUniformBuffer>(&token)) {
        bytes += Common::AlignUp(static_cast<u64>(update->data.size()), 4ULL);
    }
    const auto advance = [](u64 used, u64 step, u64 size) {
        return size > 0 ? (std::min)(used + step, size) : used + step;
    };
    cb.command_mem_used = advance(cb.command_mem_used, bytes, cb.command_mem_size);
    cb.control_mem_used = advance(cb.control_mem_used, 16, cb.control_mem_size);
    cb.current_tokens.push_back(std::move(token));
}

// --- Handle Resolution ---

std::optional<u32> DirectNvnRuntime::ResolveTextureId(u64 texture_vaddr,
                                                      const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size() || !m_textures[hdr->id - 1].alive ||
        m_textures[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

std::optional<u32> DirectNvnRuntime::ResolveSamplerId(u64 sampler_vaddr,
                                                      const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(sampler_vaddr, Magic::Sampler, mem);
    if (!hdr || hdr->id > m_samplers.size() || !m_samplers[hdr->id - 1].alive ||
        m_samplers[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

std::optional<u32> DirectNvnRuntime::ResolveTexturePoolId(u64 pool_vaddr,
                                                          const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::TexturePool, mem);
    if (!hdr || hdr->id > m_texture_pools.size() || !m_texture_pools[hdr->id - 1].alive ||
        m_texture_pools[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

std::optional<u32> DirectNvnRuntime::ResolveSamplerPoolId(u64 pool_vaddr,
                                                          const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::SamplerPool, mem);
    if (!hdr || hdr->id > m_sampler_pools.size() || !m_sampler_pools[hdr->id - 1].alive ||
        m_sampler_pools[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

std::optional<u32> DirectNvnRuntime::ResolveProgramId(u64 program_vaddr,
                                                      const GuestMemoryView& mem) const {
    const auto hdr = ReadAndVerifyHeader(program_vaddr, Magic::Program, mem);
    if (!hdr || hdr->id > m_programs.size() || !m_programs[hdr->id - 1].alive ||
        m_programs[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

void DirectNvnRuntime::RecordUnsupportedProc(std::string_view name) {
    m_stats.unsupported_proc_lookups++;
    LOG_WARNING(Render_Vulkan, "DirectNVN: unsupported proc lookup '{}'", name);
}

void DirectNvnRuntime::RecordUnsupportedCall(std::string_view name) {
    static std::mutex seen_mutex;
    static std::unordered_map<std::string, u64> seen;
    std::scoped_lock lock{seen_mutex};
    m_stats.unsupported_calls++;
    if (const u64 count = ++seen[std::string{name}]; std::has_single_bit(count)) {
        LOG_WARNING(Render_Vulkan, "DirectNVN: unsupported call '{}' (x{})", name, count);
    }
}

// --- Vulkan Replay Helpers ---

void DirectNvnRuntime::TransitionTextureLayout(vk::CommandBuffer cmdbuf, TextureEntry& tex,
                                               VkImageLayout new_layout) {
    EnsureImage(tex);
    tex.gpu->gpu_written |= new_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                       new_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    if (tex.gpu->gpu_written && !tex.packaged_block_height_log2) {
        tex.gpu->packaged_size = 0;
    }
    if (tex.gpu->current_layout == new_layout) {
        return;
    }
    VkAccessFlags src_access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkAccessFlags dst_access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkPipelineStageFlags src_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkPipelineStageFlags dst_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    if (tex.gpu->current_layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        src_access = 0;
        src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    }

    const VkImageMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = tex.gpu->current_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = *tex.gpu->image,
        .subresourceRange =
            {
                .aspectMask = tex.aspect,
                .baseMipLevel = 0,
                .levelCount = tex.levels,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
    };
    cmdbuf.PipelineBarrier(src_stage, dst_stage, 0, barrier);
    tex.gpu->current_layout = new_layout;
}

VkRenderPass DirectNvnRuntime::GetOrCreateRenderPass(const RenderPassKey& key) {
    for (const auto& [k, rp] : m_render_passes) {
        if (k == key) {
            return *rp;
        }
    }

    std::vector<VkAttachmentDescription> attachments;
    std::vector<VkAttachmentReference> color_refs;
    VkAttachmentReference depth_ref{VK_ATTACHMENT_UNUSED,
                                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    const u32 num_colors = std::min<u32>(key.num_colors, kMaxMrtAttachments);
    for (u32 i = 0; i < num_colors; ++i) {
        if (key.color_formats[i] == VK_FORMAT_UNDEFINED) {
            // An empty target keeps its index: shader outputs and clears are numbered by it.
            color_refs.push_back({VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED});
            continue;
        }
        color_refs.push_back(
            {static_cast<u32>(attachments.size()), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
        attachments.push_back({
            .flags = 0,
            .format = key.color_formats[i],
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = key.load_color ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        });
    }
    if (key.depth_format != VK_FORMAT_UNDEFINED) {
        depth_ref.attachment = static_cast<u32>(attachments.size());
        attachments.push_back({
            .flags = 0,
            .format = key.depth_format,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = key.load_depth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        });
    }

    const VkSubpassDescription subpass{
        .flags = 0,
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .inputAttachmentCount = 0,
        .pInputAttachments = nullptr,
        .colorAttachmentCount = static_cast<u32>(color_refs.size()),
        .pColorAttachments = color_refs.empty() ? nullptr : color_refs.data(),
        .pResolveAttachments = nullptr,
        .pDepthStencilAttachment =
            depth_ref.attachment != VK_ATTACHMENT_UNUSED ? &depth_ref : nullptr,
        .preserveAttachmentCount = 0,
        .pPreserveAttachments = nullptr,
    };

    vk::RenderPass rp = m_device.GetLogical().CreateRenderPass({
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .attachmentCount = static_cast<u32>(attachments.size()),
        .pAttachments = attachments.data(),
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = 0,
        .pDependencies = nullptr,
    });
    const VkRenderPass raw = *rp;
    m_render_passes.emplace_back(key, std::move(rp));
    return raw;
}

VkPipeline DirectNvnRuntime::GetOrCreateGraphicsPipeline(const PipelineKey& key,
                                                         const ProgramEntry& prog,
                                                         VkRenderPass render_pass,
                                                         VkPipelineLayout layout) {
    auto& pipelines = m_pipelines[{key.vs_hash, key.fs_hash}];
    for (std::size_t i = 0; i < pipelines.size(); ++i) {
        if (pipelines[i].first == key) {
            m_stats.pipeline_cache_hits++;
            const VkPipeline pipe = *pipelines[i].second;
            // Pipelines in use move to the front, where the next draw finds them sooner.
            if (i != 0) {
                std::swap(pipelines[i], pipelines[i / 2]);
            }
            return pipe;
        }
    }

    std::vector<VkPipelineShaderStageCreateInfo> stages;
    std::vector<vk::ShaderModule> modules;
    const auto add_stage = [&](VkShaderStageFlagBits stage, const SharedSpirv& spirv) {
        if (spirv) {
            modules.push_back(Vulkan::BuildShader(m_device, *spirv));
            stages.push_back({
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .stage = stage,
                .module = *modules.back(),
                .pName = "main",
                .pSpecializationInfo = nullptr,
            });
        }
    };
    if (prog.ms_spirv) {
        add_stage(VK_SHADER_STAGE_TASK_BIT_EXT, prog.ts_spirv);
        add_stage(VK_SHADER_STAGE_MESH_BIT_EXT, prog.ms_spirv);
    } else {
        add_stage(VK_SHADER_STAGE_VERTEX_BIT, prog.vs_spirv);
    }
    add_stage(VK_SHADER_STAGE_FRAGMENT_BIT, prog.fs_spirv);

    std::vector<VkVertexInputBindingDescription> bindings;
    for (u32 i = 0; i < key.stream_count; ++i) {
        bindings.push_back({
            .binding = i,
            .stride = key.streams[i].stride,
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        });
    }
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (u32 i = 0; i < key.attrib_count; ++i) {
        if (!key.attribs[i].Enabled() || key.attribs[i].StreamIndex() >= key.stream_count) {
            continue;
        }
        const VkFormat attr_fmt = ToVkFormat(static_cast<Format>(key.attribs[i].format));
        if (attr_fmt == VK_FORMAT_UNDEFINED) {
            RecordUnsupportedCall(fmt::format("vertex format {}", key.attribs[i].format));
            continue;
        }
        attributes.push_back({
            .location = i,
            .binding = key.attribs[i].StreamIndex(),
            .format = attr_fmt,
            .offset = key.attribs[i].relative_offset,
        });
    }

    const VkPipelineVertexInputStateCreateInfo vertex_input{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .vertexBindingDescriptionCount = static_cast<u32>(bindings.size()),
        .pVertexBindingDescriptions = bindings.data(),
        .vertexAttributeDescriptionCount = static_cast<u32>(attributes.size()),
        .pVertexAttributeDescriptions = attributes.data(),
    };

    const VkPipelineInputAssemblyStateCreateInfo input_assembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .topology = ToVkTopology(key.topology),
        .primitiveRestartEnable = key.primitive_restart ? VK_TRUE : VK_FALSE,
    };

    const VkPipelineViewportStateCreateInfo viewport_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .viewportCount = 1,
        .pViewports = nullptr,
        .scissorCount = 1,
        .pScissors = nullptr,
    };

    const VkPipelineRasterizationStateCreateInfo rasterizer{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .depthClampEnable = VK_FALSE,
        .rasterizerDiscardEnable = VK_FALSE,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = ToVkCullMode(static_cast<Face>(key.polygon.cull_face)),
        .frontFace = ToVkFrontFace(static_cast<FrontFace>(key.polygon.front_face)),
        .depthBiasEnable = VK_FALSE,
        .depthBiasConstantFactor = 0.0f,
        .depthBiasClamp = 0.0f,
        .depthBiasSlopeFactor = 0.0f,
        .lineWidth = 1.0f,
    };

    const VkPipelineMultisampleStateCreateInfo multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        .sampleShadingEnable = VK_FALSE,
        .minSampleShading = 1.0f,
        .pSampleMask = nullptr,
        .alphaToCoverageEnable = key.multisample.alpha_to_coverage_enable ? VK_TRUE : VK_FALSE,
        .alphaToOneEnable = VK_FALSE,
    };

    const VkPipelineDepthStencilStateCreateInfo depth_stencil{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .depthTestEnable = key.depth_stencil.depth_test_enable ? VK_TRUE : VK_FALSE,
        .depthWriteEnable = key.depth_stencil.depth_write_enable ? VK_TRUE : VK_FALSE,
        .depthCompareOp = ToVkCompareOp(static_cast<CompareFunc>(key.depth_stencil.depth_func)),
        .depthBoundsTestEnable = VK_FALSE,
        .stencilTestEnable = VK_FALSE,
        .front = {},
        .back = {},
        .minDepthBounds = 0.0f,
        .maxDepthBounds = 1.0f,
    };

    std::array<VkPipelineColorBlendAttachmentState, kMaxMrtAttachments> blend_atts{};
    const u32 num_color_atts = std::min<u32>(key.num_colors, kMaxMrtAttachments);
    for (u32 i = 0; i < num_color_atts; ++i) {
        const bool blend_on = ((key.color.blend_enable_mask >> i) & 1U) != 0;
        const u32 cm = (key.channel_mask.mask >> (i * 4U)) & 0xFU;
        const VkColorComponentFlags write_mask =
            ((cm & 1U) ? VK_COLOR_COMPONENT_R_BIT : 0U) |
            ((cm & 2U) ? VK_COLOR_COMPONENT_G_BIT : 0U) |
            ((cm & 4U) ? VK_COLOR_COMPONENT_B_BIT : 0U) |
            ((cm & 8U) ? VK_COLOR_COMPONENT_A_BIT : 0U);
        const BlendStatePod& blend = key.blend[i];
        blend_atts[i] = {
            .blendEnable = blend_on ? VK_TRUE : VK_FALSE,
            .srcColorBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(blend.src_color)),
            .dstColorBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(blend.dst_color)),
            .colorBlendOp = ToVkBlendOp(static_cast<BlendEquation>(blend.color_eq)),
            .srcAlphaBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(blend.src_alpha)),
            .dstAlphaBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(blend.dst_alpha)),
            .alphaBlendOp = ToVkBlendOp(static_cast<BlendEquation>(blend.alpha_eq)),
            .colorWriteMask = write_mask,
        };
    }

    const VkPipelineColorBlendStateCreateInfo color_blend{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .logicOpEnable = VK_FALSE,
        .logicOp = VK_LOGIC_OP_COPY,
        .attachmentCount = num_color_atts,
        .pAttachments = num_color_atts > 0 ? blend_atts.data() : nullptr,
        .blendConstants = {0.0f, 0.0f, 0.0f, 0.0f},
    };

    const std::array<VkDynamicState, 3> dyn_states{VK_DYNAMIC_STATE_VIEWPORT,
                                                   VK_DYNAMIC_STATE_SCISSOR,
                                                   VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    const VkPipelineDynamicStateCreateInfo dynamic_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .dynamicStateCount = static_cast<u32>(dyn_states.size()),
        .pDynamicStates = dyn_states.data(),
    };

    const auto build_start = std::chrono::steady_clock::now();
    vk::Pipeline pipe = m_device.GetLogical().CreateGraphicsPipeline(
        {
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stageCount = static_cast<u32>(stages.size()),
            .pStages = stages.data(),
            .pVertexInputState = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pTessellationState = nullptr,
            .pViewportState = &viewport_state,
            .pRasterizationState = &rasterizer,
            .pMultisampleState = &multisample,
            .pDepthStencilState = &depth_stencil,
            .pColorBlendState = &color_blend,
            .pDynamicState = &dynamic_state,
            .layout = layout,
            .renderPass = render_pass,
            .subpass = 0,
            .basePipelineHandle = VK_NULL_HANDLE,
            .basePipelineIndex = -1,
        },
        *m_pipeline_cache);

    LogSlowPipeline("graphics", prog.vs_hash, build_start);
    const VkPipeline raw = *pipe;
    pipelines.emplace_back(key, std::move(pipe));
    m_stats.pipelines_created++;
    return raw;
}

VkPipeline DirectNvnRuntime::GetOrCreateComputePipeline(const ProgramEntry& prog,
                                                        VkPipelineLayout layout) {
    for (const auto& [hash, pipe] : m_compute_pipelines) {
        if (hash == prog.cs_hash) {
            m_stats.pipeline_cache_hits++;
            return *pipe;
        }
    }
    const auto build_start = std::chrono::steady_clock::now();
    const vk::ShaderModule module = Vulkan::BuildShader(m_device, *prog.cs_spirv);
    vk::Pipeline pipe = m_device.GetLogical().CreateComputePipeline(
        {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stage =
                {
                    .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module = *module,
                    .pName = "main",
                    .pSpecializationInfo = nullptr,
                },
            .layout = layout,
            .basePipelineHandle = VK_NULL_HANDLE,
            .basePipelineIndex = -1,
        },
        *m_pipeline_cache);
    LogSlowPipeline("compute", prog.cs_hash, build_start);
    const VkPipeline raw = *pipe;
    m_compute_pipelines.emplace_back(prog.cs_hash, std::move(pipe));
    m_stats.pipelines_created++;
    return raw;
}

// --- Direct Vulkan Replay (`nvnQueueSubmitCommands`) ---

void DirectNvnRuntime::QueueSubmitCommands(u64 queue_vaddr, s32 num_commands,
                                           std::span<const NvnCommandHandle> handles,
                                           GuestMemoryView& mem) {
    if (num_commands <= 0) {
        return;
    }
    handles = handles.first(std::min(static_cast<std::size_t>(num_commands), handles.size()));
    // Guest memory is read when a submission runs, so data the game writes before it signals an
    // event must be there first. It may signal only after this call returns.
    // shortcut: one line for all queues. Upgrade to one per queue when a game polls another queue's
    // fence before it signals.
    AddWork({.queue_vaddr = queue_vaddr, .handles = {handles.begin(), handles.end()}}, false, mem);
}

void DirectNvnRuntime::ExecuteSubmission(u64 queue_vaddr,
                                         std::span<const NvnCommandHandle> handles,
                                         GuestMemoryView& mem) {
    const auto qhdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    if (!qhdr || qhdr->id > m_queues.size()) {
        return;
    }
    auto& queue = m_queues[qhdr->id - 1];
    if (!queue.alive || queue.generation != qhdr->generation) {
        return;
    }
    ApplyTextureChanges();
    for (auto& other : m_queues) {
        if (other.alive) {
            PollQueueCompletions(other);
        }
    }
    const u64 completed_tick = SafeCompletedTick();
    for (auto& pool : m_pools) {
        std::scoped_lock contents{ContentsLock(pool)};
        pool.sent.erase(pool.sent.begin(), pool.sent.upper_bound(completed_tick));
    }
    const bool upper_left_origin =
        queue.device_id != 0 && queue.device_id <= m_devices.size() &&
        m_devices[queue.device_id - 1].window_origin_mode == WindowOriginMode::UpperLeft;
    const u64 submission_tick = BeginTick();
    bool submitted = false;
    SCOPE_EXIT {
        if (!submitted) {
            // The copies it recorded never ran, so what they claimed belongs to the next ones.
            for (auto& pool : m_pools) {
                std::scoped_lock contents{ContentsLock(pool)};
                if (pool.read_tick == submission_tick) {
                    pool.changed = true;
                    if (const auto sent = pool.sent.extract(submission_tick)) {
                        pool.sent[kNextTick] += sent.mapped();
                    }
                }
            }
        }
        AbandonTick(); // nothing to do once it is in flight
    };

    auto cmd_alloc = AllocateCommandBuffer();
    vk::CommandBuffer cmd(cmd_alloc.get(), m_device.GetDispatchLoader());
    std::vector<vk::Buffer> batch_transient_buffers;
    std::deque<vk::Buffer> driver_blocks; // joins batch_transient_buffers at the end
    const auto begin = [&] {
        cmd.Begin({
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo = nullptr,
        });
    };
    begin();
    const auto submit = [&](VkFence fence) {
        cmd.End();
        const VkSubmitInfo submit_info{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .pNext = nullptr,
            .waitSemaphoreCount = 0,
            .pWaitSemaphores = nullptr,
            .pWaitDstStageMask = nullptr,
            .commandBufferCount = 1,
            .pCommandBuffers = cmd.address(),
            .signalSemaphoreCount = 0,
            .pSignalSemaphores = nullptr,
        };
        SubmitGraphicsQueue(submit_info, fence);
    };

    // The GPU starts on a long submission while the rest is still recorded. The parts share one
    // tick, and the fence of the last part covers them all.
    constexpr u64 kDrawsPerPart = 150;
    std::vector<OwnedCommandBuffer> started_parts;
    u64 part_begin = m_stats.direct_draws;
    SCOPE_EXIT {
        if (!submitted && !started_parts.empty()) {
            // Nothing else would keep what they use until the GPU is done.
            std::unique_lock queue_lock = m_external_submit_mutex != nullptr
                                              ? std::unique_lock{*m_external_submit_mutex}
                                              : std::unique_lock<std::mutex>{};
            m_device.GetLogical().WaitIdle();
        }
    };

    // Dynamic replay state for this submission
    u32 num_color_rts = 0;
    CmdSetRenderTargets render_targets{};
    std::array<u32, kMaxMrtAttachments> color_tex_ids{};
    u32 depth_tex_id = 0;
    u32 program_id = 0;
    u32& bound_tex_pool_id = queue.bound_tex_pool_id;
    u32& bound_smp_pool_id = queue.bound_smp_pool_id;

    // Unified-memory coherency helper: on Switch, CpuUncached pools are written directly by the
    // guest CPU without explicit FlushMappedRange. Sync the referenced range before GPU reads it.
    // Commands see guest memory as it is at submission, so each byte is copied once. Copying it again
    // could also undo what an earlier part of the submission has written by then.
    // Both hold GPU addresses, which no two pools share. A range is in one of them, or in both.
    boost::icl::interval_set<u64> synced_ranges; // sent if new, not compared
    boost::icl::interval_set<u64> compared_ranges;
    boost::container::small_vector<std::pair<u64, u64>, 8> missing;
    auto sync_guest_buffer = [&](const ResolvedBuffer& res, u64 size, bool gpu_writes = false) {
        const bool compare = gpu_writes || size <= kMaxUnflushedCompare;
        if (size == 0 || res.pool_id == 0 || res.pool_id > m_pools.size()) {
            return;
        }
        auto& pool = m_pools[res.pool_id - 1];
        if (gpu_writes) {
            NoteGpuWrite(pool, res.offset, size);
        }
        const u64 begin = pool.gpu_base + res.offset;
        // Without a copy to compare with, both ways send every byte.
        const bool whole = compare || pool.cpu_copy.empty();
        missing.clear();
        ForEachMissing(compared_ranges, begin, begin + size, [&](u64 from, u64 to) {
            if (whole) {
                missing.emplace_back(from, to);
            } else {
                ForEachMissing(synced_ranges, from, to,
                               [&](u64 at, u64 end) { missing.emplace_back(at, end); });
            }
        });
        if (missing.empty()) {
            return;
        }
        if (!pool.alive || !pool.host_visible || !pool.vk_buffer || pool.guest_vaddr == 0) {
            return;
        }
        if (res.offset > pool.size || size > pool.size - res.offset ||
            res.offset > (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
            return;
        }
        auto mapped = pool.vk_buffer.Mapped();
        if (res.offset <= mapped.size() && size <= mapped.size() - res.offset) {
            std::scoped_lock contents{ContentsLock(pool)};
            for (const auto& [from, to] : missing) {
                SyncPool(pool, from - pool.gpu_base, to - from,
                         compare ? PoolSync::Changed : PoolSync::FirstUse, mem);
            }
            (whole ? compared_ranges : synced_ranges)
                .add(boost::icl::interval<u64>::right_open(begin, begin + size));
        }
    };
    // Buffers this submission has resolved and synced: later draws use many of them again.
    struct SyncedBuffer {
        NvnBufferAddress address = 0;
        u64 size = 0;
        u64 synced = 0;
        ResolvedBuffer buffer{};
    };
    constexpr std::size_t kSyncedBuffers = 1024;
    std::vector<SyncedBuffer> synced_buffers(kSyncedBuffers);
    const auto resolve_synced = [&](NvnBufferAddress address, u64 size,
                                    u64 synced) -> std::optional<ResolvedBuffer> {
        auto& entry = synced_buffers[(address >> 4 ^ address >> 14) % kSyncedBuffers];
        if (address != 0 && entry.address == address && entry.size == size &&
            entry.synced == synced) {
            return entry.buffer;
        }
        const auto resolved = ResolveGpuAddress(address, size, mem);
        if (resolved) {
            sync_guest_buffer(*resolved, synced);
            entry = {address, size, synced, *resolved};
        }
        return resolved;
    };
    VkViewport viewport{0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {64, 64}};
    CmdBindVertexAttribState vertex_attribs{};
    CmdBindVertexStreamState vertex_streams{};
    constexpr std::size_t kNumStages = 8;
    constexpr std::size_t kMaxSlots = 16;
    constexpr std::size_t kMaxTexSlots = 32;
    std::array<std::pair<NvnBufferAddress, u64>, kMaxVertexStreams> vertex_buffers{};
    std::array<std::array<std::pair<NvnBufferAddress, u64>, kMaxSlots>, kNumStages> bound_ubos{};
    std::array<std::array<std::pair<NvnBufferAddress, u64>, kMaxSlots>, kNumStages> bound_ssbos{};
    struct BoundTexture {
        u32 first = 0;  // texture id
        u32 second = 0; // sampler id
        TextureViewPod view{};
    };
    std::array<std::array<BoundTexture, kMaxTexSlots>, kNumStages> bound_textures{};
    std::array<std::array<BoundTexture, kMaxTexSlots>, kNumStages> bound_images{};
    std::array<f32, 4> blend_color{};
    bool render_enabled = true;
    bool rasterizer_discard = false;
    bool primitive_restart = false;
    std::pair<NvnBufferAddress, u64> bound_ubo{0, 0};
    std::pair<NvnBufferAddress, u64> bound_ssbo{0, 0};
    BoundTexture bound_tex_sampler;
    std::array<BlendStatePod, kMaxMrtAttachments> blend_states{};
    ColorStatePod color_state{};
    ChannelMaskStatePod channel_mask_state{};
    MultisampleStatePod multisample_state{};
    DepthStencilStatePod depth_stencil_state{};
    PolygonStatePod polygon_state{};

    // What the command buffer has bound for graphics, to skip binds that change nothing.
    struct GraphicsBinds {
        VkPipeline pipeline = VK_NULL_HANDLE;
        std::optional<VkViewport> viewport;
        std::optional<VkRect2D> scissor;
        std::optional<std::array<f32, 4>> blend;
        std::array<std::pair<VkBuffer, VkDeviceSize>, kMaxVertexStreams> vertex{};
    } binds;

    bool in_render_pass = false;
    VkRenderPass active_rp = VK_NULL_HANDLE;
    RenderPassKey active_rp_key{};
    u32 fb_width = 0;
    u32 fb_height = 0;

    auto end_render_pass = [&]() {
        if (in_render_pass) {
            cmd.EndRenderPass();
            in_render_pass = false;
            active_rp = VK_NULL_HANDLE;
        }
    };

    auto ensure_render_pass = [&]() -> bool {
        if (in_render_pass) {
            return true;
        }
        if (num_color_rts == 0 && depth_tex_id == 0) {
            return false;
        }
        std::vector<VkImageView> views;
        RenderPassKey rp_key{};
        fb_width = 0;
        fb_height = 0;
        const auto attach = [&](u32 id, const TextureViewPod& pod, VkImageLayout layout) {
            auto* const live = ReplayTexture(id);
            if (live == nullptr) {
                return VK_FORMAT_UNDEFINED;
            }
            auto& tex = *live;
            const auto wanted = static_cast<Format>(pod.format);
            const FormatBlock block = GetFormatBlock(tex.format);
            const bool reformat =
                (pod.flags & ViewHasFormat) != 0 && !IsDepthFormat(tex.format) &&
                !IsDepthFormat(wanted) && ToVkFormat(wanted) != VK_FORMAT_UNDEFINED &&
                GetFormatBlock(wanted).bytes == block.bytes;
            if (block.width > 1 &&
                (!reformat || GetFormatBlock(wanted).width > 1 || IsAstc(tex.format))) {
                RecordUnsupportedCall("compressed render target");
                return VK_FORMAT_UNDEFINED;
            }
            TransitionTextureLayout(cmd, tex, layout);
            views.push_back(GetTextureView(tex, pod, ViewUse::Attachment));
            const u32 level =
                (pod.flags & ViewHasLevels) != 0 ? std::min<u32>(pod.min_level, tex.levels - 1) : 0U;
            // A view of a compressed texture has one texel per block.
            const u32 width =
                Common::DivCeil(std::max(1U, tex.width >> level), u32{block.width});
            const u32 height =
                Common::DivCeil(std::max(1U, tex.height >> level), u32{block.height});
            fb_width = fb_width == 0 ? width : std::min(fb_width, width);
            fb_height = fb_height == 0 ? height : std::min(fb_height, height);
            return reformat ? ToVkFormat(wanted) : tex.vk_format;
        };
        rp_key.num_colors = num_color_rts;
        for (u32 i = 0; i < num_color_rts; ++i) {
            rp_key.color_formats[i] = attach(color_tex_ids[i], render_targets.color_views[i],
                                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        rp_key.depth_format = attach(depth_tex_id, render_targets.depth_view,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        if (views.empty()) {
            return false;
        }

        active_rp = GetOrCreateRenderPass(rp_key);
        active_rp_key = rp_key;
        vk::Framebuffer fb = m_device.GetLogical().CreateFramebuffer({
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .renderPass = active_rp,
            .attachmentCount = static_cast<u32>(views.size()),
            .pAttachments = views.data(),
            .width = fb_width,
            .height = fb_height,
            .layers = 1,
        });
        const VkRenderPassBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .pNext = nullptr,
            .renderPass = active_rp,
            .framebuffer = *fb,
            .renderArea = {{0, 0}, {fb_width, fb_height}},
            .clearValueCount = 0,
            .pClearValues = nullptr,
        };
        cmd.BeginRenderPass(begin_info, VK_SUBPASS_CONTENTS_INLINE);
        in_render_pass = true;

        // Defer framebuffer destruction until after this submission completes.
        DeferredResource def{};
        def.retired_tick = submission_tick;
        def.framebuffer = std::move(fb);
        m_deferred_destruction.push_back(std::move(def));
        return true;
    };

    const auto guest_address_of = [&](NvnBufferAddress address, u64 size) -> u64 {
        const auto resolved = LocateGpuAddress(address, size);
        const u64 base = resolved ? m_pools[resolved->pool_id - 1].guest_vaddr : 0;
        return base != 0 ? base + resolved->offset : 0;
    };

    const auto slot_of = [](auto& stages, const ReflectedBinding& rb) {
        auto& slots = stages[std::min(static_cast<std::size_t>(rb.stage), kNumStages - 1)];
        return rb.nvn_slot < slots.size() ? &slots[rb.nvn_slot] : nullptr;
    };
    const auto live_texture = [&](const BoundTexture* bound) -> TextureEntry* {
        return bound != nullptr ? ReplayTexture(bound->first) : nullptr;
    };
    // Texture and image ids index the same descriptor pool.
    const auto pool_texture = [&](u32 slot) -> BoundTexture {
        if (bound_tex_pool_id == 0 || bound_tex_pool_id > m_texture_pools.size()) {
            return {};
        }
        const auto& pool = m_texture_pools[bound_tex_pool_id - 1];
        if (!pool.alive || slot >= pool.slots.size()) {
            return {};
        }
        const auto& entry = pool.slots[slot];
        if (ReplayTexture(entry.texture_id) == nullptr ||
            m_live_textures[entry.texture_id - 1] != entry.generation) {
            return {};
        }
        return {entry.texture_id, 0, entry.view};
    };
    const auto packed_texture = [&](u32 handle) -> BoundTexture {
        BoundTexture bound = pool_texture(handle & 0xFFFFFU);
        const u32 slot = handle >> 20;
        if (bound_smp_pool_id != 0 && bound_smp_pool_id <= m_sampler_pools.size() &&
            m_sampler_pools[bound_smp_pool_id - 1].alive &&
            slot < m_sampler_pools[bound_smp_pool_id - 1].slots.size()) {
            bound.second = m_sampler_pools[bound_smp_pool_id - 1].slots[slot];
        }
        return bound;
    };
    const auto read_gpu = [&](NvnBufferAddress address) -> std::optional<u64> {
        const auto resolved = LocateGpuAddress(address, sizeof(u32));
        u64 value = 0;
        if (!resolved || m_pools[resolved->pool_id - 1].guest_vaddr == 0 ||
            !mem.ReadBytes(m_pools[resolved->pool_id - 1].guest_vaddr + resolved->offset, &value,
                           std::min<u64>(resolved->remaining_size, sizeof(value)))) {
            return std::nullopt;
        }
        return value;
    };
    const auto uniform_address = [&](ShaderStage stage, u32 slot) -> NvnBufferAddress {
        const auto& slots = bound_ubos[static_cast<std::size_t>(stage)];
        return slot < slots.size() ? slots[slot].first : 0;
    };
    // The memory a uniform or storage binding reads, or nothing when it is not bound.
    const auto binding_memory = [&](const ReflectedBinding& rb) -> std::pair<NvnBufferAddress, u64> {
        if (rb.source == BindingSource::ShaderConstants) {
            return {rb.data_address, rb.data_size};
        }
        if (rb.source == BindingSource::None) {
            return {};
        }
        const bool ssbo = rb.kind == ReflectedBindingKind::StorageBuffer;
        const bool pointer = rb.source == BindingSource::UniformPointer;
        const bool in_uniforms = pointer || rb.source == BindingSource::UniformRecord;
        const auto* bound = slot_of(ssbo && !in_uniforms ? bound_ssbos : bound_ubos, rb);
        const bool nested = ssbo && rb.indirect_offset != ~0U;
        if (bound == nullptr || (!pointer && !nested)) {
            return bound != nullptr ? *bound : std::pair<NvnBufferAddress, u64>{};
        }
        const auto read_pointer = [&](NvnBufferAddress from) -> u64 {
            u64 value = 0;
            const auto holder = LocateGpuAddress(from, sizeof(value));
            if (!holder || m_pools[holder->pool_id - 1].guest_vaddr == 0 ||
                !mem.Read(m_pools[holder->pool_id - 1].guest_vaddr + holder->offset, value)) {
                return 0;
            }
            return value;
        };
        NvnBufferAddress address = bound->first;
        if (pointer) {
            address = read_pointer(address + rb.cbuf_offset);
        }
        if (nested && address != 0) {
            address = read_pointer(address + rb.indirect_offset);
        }
        // The pointer carries no size: the shader may read to the end of the pool.
        const auto target = LocateGpuAddress(address, 1);
        return target ? std::pair<NvnBufferAddress, u64>{address, target->remaining_size}
                      : std::pair<NvnBufferAddress, u64>{};
    };
    // The textures of a binding: one, or a table the shader indexes.
    using BoundTextures = boost::container::small_vector<BoundTexture, 4>;
    const auto textures_of = [&](const ProgramEntry& prog,
                                 const ReflectedBinding& rb) -> BoundTextures {
        if (rb.handle_program.empty()) {
            const bool image = rb.kind == ReflectedBindingKind::StorageImage;
            const auto* bound = slot_of(image ? bound_images : bound_textures, rb);
            return BoundTextures(1, bound != nullptr ? *bound : BoundTexture{});
        }
        const auto read_cbuf = [&](u32 index, u32 offset) -> u32 {
            // The program aligns its table's address the way the shader does, from c[0]'s records.
            if (index == 0 && rb.stage != ShaderStage::Compute) {
                for (std::size_t st = 0; st < kNumStages; ++st) {
                    const u32 records = DriverStorageOffset(static_cast<ShaderStage>(st));
                    if (static_cast<ShaderStage>(st) != ShaderStage::Compute && offset >= records &&
                        offset - records < kMaxSlots * 16) {
                        const auto& [address, size] = bound_ssbos[st][(offset - records) / 16];
                        const std::array<u32, 4> record{
                            static_cast<u32>(address), static_cast<u32>(address >> 32),
                            static_cast<u32>(std::min<u64>(size, UINT32_MAX)), 0};
                        return record[(offset - records) % 16 / 4];
                    }
                }
            }
            NvnBufferAddress base = 0;
            if (index >= 3) {
                base = uniform_address(rb.stage, index - 3);
            } else {
                const auto it = std::ranges::find_if(
                    prog.reflected_bindings, [&](const ReflectedBinding& other) {
                        return index == 1 && other.stage == rb.stage &&
                               other.source == BindingSource::ShaderConstants;
                    });
                if (it == prog.reflected_bindings.end()) {
                    RecordUnsupportedCall("texture handle from the driver's constants");
                    return 0;
                }
                base = it->data_address;
            }
            return base != 0 ? static_cast<u32>(read_gpu(base + offset).value_or(0)) : 0;
        };
        const auto read_storage = [&](u32 binding, u32 offset) -> u32 {
            for (const auto& other : prog.reflected_bindings) {
                if (other.kind != ReflectedBindingKind::StorageBuffer || other.stage != rb.stage ||
                    binding-- != 0) {
                    continue;
                }
                // The program adds the low address bits itself, as the shader does.
                const u64 base =
                    binding_memory(other).first & ~(m_device.GetStorageBufferAlignment() - 1);
                return base != 0 ? static_cast<u32>(read_gpu(base + offset).value_or(0)) : 0;
            }
            return 0;
        };
        BoundTextures textures(rb.descriptor_count);
        for (u32 element = 0; element < rb.descriptor_count; ++element) {
            textures[element] = packed_texture(
                Shader::EvaluateHandleProgram(rb.handle_program, read_cbuf, read_storage, element)
                    .value_or(0));
        }
        return textures;
    };
    // Puts every texture the program reads into the layout its descriptor needs. Layout changes
    // cannot happen inside a render pass, so this runs before ensure_render_pass.
    // Keeps them for write_descriptors: per binding, what textures_of found.
    std::vector<BoundTextures> prepared_textures;
    const auto prepare_textures = [&](const ProgramEntry& prog) {
        if (prepared_textures.size() < prog.reflected_bindings.size()) {
            prepared_textures.resize(prog.reflected_bindings.size());
        }
        if (!prog.reflected_dsl || prog.reflected_bindings.empty()) {
            if (auto* tex = live_texture(&bound_tex_sampler);
                tex != nullptr && tex->gpu->current_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                end_render_pass();
                TransitionTextureLayout(cmd, *tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }
        for (std::size_t bi = 0; bi < prog.reflected_bindings.size(); ++bi) {
            const auto& rb = prog.reflected_bindings[bi];
            const bool image = rb.kind == ReflectedBindingKind::StorageImage;
            if (!image && rb.kind != ReflectedBindingKind::CombinedImageSampler) {
                continue;
            }
            const VkImageLayout layout =
                image ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            prepared_textures[bi] = textures_of(prog, rb);
            for (const BoundTexture& bound : prepared_textures[bi]) {
                auto* tex = live_texture(&bound);
                if (tex != nullptr && tex->gpu->packaged_size != 0) {
                    end_render_pass();
                    UploadPackagedTexture(cmd, *tex, mem, batch_transient_buffers);
                }
                // shortcut: copied on every submission that samples it, as the CPU can write it without
                // telling. Upgrade to flushed ranges when a game samples large linear textures.
                if (tex != nullptr && tex->stride != 0 && !tex->gpu->gpu_written &&
                    tex->gpu->linear_upload_tick != submission_tick) {
                    end_render_pass();
                    tex->gpu->linear_upload_tick = submission_tick;
                    UploadLinearTexture(cmd, *tex, mem, batch_transient_buffers);
                }
                if (tex != nullptr && tex->gpu->current_layout != layout) {
                    end_render_pass();
                    TransitionTextureLayout(cmd, *tex, layout);
                }
            }
        }
    };
    // c[0] as the driver would fill it, rebuilt after a storage buffer binding or a draw's base
    // vertex or instance changed.
    std::optional<VkDescriptorBufferInfo> driver_constants;
    std::array<s32, 2> driver_draw_bases{};
    const auto set_draw_bases = [&](s32 base_vertex, s32 base_instance) {
        const std::array<s32, 2> bases{base_vertex, base_instance};
        if (bases != driver_draw_bases) {
            driver_draw_bases = bases;
            driver_constants.reset();
        }
        return true;
    };
    vk::Buffer* driver_block = nullptr;
    VkDeviceSize driver_block_used = 0;
    const auto write_driver_block =
        [&](const std::array<u8, kDriverConstantsSize>& data) -> VkDescriptorBufferInfo {
        constexpr VkDeviceSize kBlockSize = 64 * 1024;
        if (driver_block == nullptr || driver_block_used + kDriverConstantsSize > kBlockSize) {
            driver_blocks.push_back(m_memory_allocator.CreateBuffer(
                {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .size = kBlockSize,
                    .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                    .queueFamilyIndexCount = 0,
                    .pQueueFamilyIndices = nullptr,
                },
                Vulkan::MemoryUsage::Upload));
            driver_block = &driver_blocks.back();
            driver_block_used = 0;
        }
        std::memcpy(driver_block->Mapped().data() + driver_block_used, data.data(), data.size());
        driver_block->Flush();
        const VkDescriptorBufferInfo info{**driver_block, driver_block_used, data.size()};
        driver_block_used += data.size(); // a multiple of 256, any device's offset alignment
        return info;
    };
    const auto put_buffer_record = [](std::array<u8, kDriverConstantsSize>& data, std::size_t at,
                                      const std::pair<NvnBufferAddress, u64>& buffer) {
        const u32 size = static_cast<u32>(std::min<u64>(buffer.second, UINT32_MAX));
        std::memcpy(data.data() + at, &buffer.first, sizeof(buffer.first));
        std::memcpy(data.data() + at + sizeof(buffer.first), &size, sizeof(size));
    };
    const auto get_driver_constants = [&]() -> VkDescriptorBufferInfo {
        if (driver_constants) {
            return *driver_constants;
        }
        std::array<u8, kDriverConstantsSize> data{};
        for (std::size_t st = 0; st < kNumStages; ++st) {
            if (static_cast<ShaderStage>(st) == ShaderStage::Compute) {
                continue;
            }
            for (std::size_t slot = 0; slot < kMaxSlots; ++slot) {
                put_buffer_record(data, DriverStorageOffset(static_cast<ShaderStage>(st)) + slot * 16,
                                  bound_ssbos[st][slot]);
            }
        }
        std::memcpy(data.data() + kDriverBaseVertexOffset, driver_draw_bases.data(),
                    sizeof(driver_draw_bases));
        driver_constants = write_driver_block(data);
        return *driver_constants;
    };
    // The packed block of a Switch 2 compute program; texture handles stay 0, descriptors replace
    // them.
    std::array<u8, kMaxPushConstantBytes> compute_push{};
    std::array<u32, 3> compute_groups{};
    const auto get_compute_constants =
        [&](const ComputeConstantsLayout& layout) -> VkDescriptorBufferInfo {
        std::array<u8, kDriverConstantsSize> data{};
        constexpr auto st = static_cast<std::size_t>(ShaderStage::Compute);
        std::memcpy(data.data(), compute_groups.data(), sizeof(compute_groups));
        std::memcpy(data.data() + ComputeConstantsLayout::kPushOffset, compute_push.data(),
                    layout.push_dwords * sizeof(u32));
        for (std::size_t i = 0; i < std::min<std::size_t>(layout.uniforms, kMaxSlots); ++i) {
            put_buffer_record(data, layout.UniformOffset() + i * 16, bound_ubos[st][i]);
        }
        for (std::size_t i = 0; i < std::min<std::size_t>(layout.storages, kMaxSlots); ++i) {
            put_buffer_record(data, layout.StorageOffset() + i * 16, bound_ssbos[st][i]);
        }
        return write_driver_block(data);
    };
    // Kept between draws for their memory.
    std::vector<VkDescriptorBufferInfo> buf_infos;
    std::vector<boost::container::small_vector<VkDescriptorImageInfo, 4>> img_infos;
    std::vector<VkWriteDescriptorSet> writes;
    // The program's textures come from the prepare_textures call before it.
    const auto write_descriptors = [&](const ProgramEntry& prog, VkDescriptorSet dset) -> bool {
        writes.clear();
        if (buf_infos.size() < prog.reflected_bindings.size()) {
            buf_infos.resize(prog.reflected_bindings.size());
            img_infos.resize(prog.reflected_bindings.size());
        }
        for (std::size_t bi = 0; bi < prog.reflected_bindings.size(); ++bi) {
            const auto& rb = prog.reflected_bindings[bi];
            if (std::ranges::any_of(writes, [&rb](const VkWriteDescriptorSet& write) {
                    return write.dstBinding == rb.vk_binding;
                })) {
                continue;
            }
            VkWriteDescriptorSet write{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = dset,
                .dstBinding = rb.vk_binding,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .pImageInfo = nullptr,
                .pBufferInfo = nullptr,
                .pTexelBufferView = nullptr,
            };
            if (rb.kind == ReflectedBindingKind::UniformBuffer ||
                rb.kind == ReflectedBindingKind::StorageBuffer) {
                const bool ssbo = rb.kind == ReflectedBindingKind::StorageBuffer;
                buf_infos[bi] = {*m_dummy_ubo, 0, 256};
                if (rb.source == BindingSource::DriverConstants) {
                    buf_infos[bi] = prog.compute_constants.size != 0
                                        ? get_compute_constants(prog.compute_constants)
                                        : get_driver_constants();
                } else if (const auto [address, size] = binding_memory(rb);
                           address != 0 && size > 0) {
                    // shortcut: only 4 MiB behind a bare pointer are copied from uncached guest
                    // memory; copy what changed when a shader reads further there.
                    const bool sized = rb.source != BindingSource::UniformPointer &&
                                       rb.indirect_offset == ~0U;
                    if (auto res = resolve_synced(address, size,
                                                  sized ? size : std::min<u64>(size, 4ULL << 20))) {
                        if (rb.is_written) {
                            NoteGpuWrite(m_pools[res->pool_id - 1], res->offset, size);
                        }
                        // The shader adds the low address bits itself.
                        const u64 low =
                            ssbo ? res->offset % m_device.GetStorageBufferAlignment() : 0;
                        const u64 limit = ssbo ? m_device.GetMaxStorageBufferRange() : 0x10000;
                        buf_infos[bi] = {res->vk_buffer, res->offset - low,
                                         std::min<u64>(size + low, limit)};
                    }
                }
                if (ssbo) {
                    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                }
                write.pBufferInfo = &buf_infos[bi];
            } else if (rb.kind == ReflectedBindingKind::StorageImage) {
                const auto* bound = slot_of(bound_images, rb);
                auto* tex = live_texture(bound);
                const VkImageView view =
                    tex != nullptr ? GetTextureView(*tex, bound->view, ViewUse::Storage, rb.texture_type)
                                   : VK_NULL_HANDLE;
                if (view == VK_NULL_HANDLE) {
                    RecordUnsupportedCall("storage image without a usable binding");
                    return false;
                }
                img_infos[bi].assign(1, {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
                write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                write.pImageInfo = img_infos[bi].data();
            } else {
                img_infos[bi].clear();
                for (const BoundTexture& bound : prepared_textures[bi]) {
                    auto& image_info = img_infos[bi].emplace_back(
                        VkDescriptorImageInfo{*m_dummy_sampler,
                                              m_device.HasNullDescriptor() ? VK_NULL_HANDLE
                                                                           : *m_dummy_image_view,
                                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
                    auto* tex = live_texture(&bound);
                    if (tex == nullptr || (tex->target == TextureTarget::Target3D) !=
                                              (rb.texture_type == Shader::TextureType::Color3D)) {
                        continue;
                    }
                    image_info.imageView =
                        GetTextureView(*tex, bound.view, ViewUse::Sampled, rb.texture_type);
                    if (bound.second != 0 && bound.second <= m_samplers.size() &&
                        m_samplers[bound.second - 1].alive) {
                        image_info.sampler = m_samplers[bound.second - 1].sampler;
                    }
                }
                write.descriptorCount = static_cast<u32>(img_infos[bi].size());
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = img_infos[bi].data();
            }
            writes.push_back(write);
        }
        m_device.GetLogical().UpdateDescriptorSets(writes, {});
        return true;
    };

    // NVN keeps {count, first} where Vulkan wants three group counts, and the GPU writes them: copy
    // the count into a {count, 1, 1} record.
    // shortcut: leaves the render pass for each draw, gather a pass's draws if that shows in a
    // profile. A first task other than 0 is ignored.
    vk::Buffer* mesh_args = nullptr;
    VkDeviceSize mesh_args_used = 0;
    const auto mesh_indirect_args =
        [&](NvnBufferAddress address) -> std::optional<std::pair<VkBuffer, VkDeviceSize>> {
        const auto source = ResolveGpuAddress(address, sizeof(u32), mem);
        if (!source) {
            return std::nullopt;
        }
        constexpr VkDeviceSize kBlockSize = 16 * 1024;
        constexpr std::array<u32, 4> kRecord{0, 1, 1, 0};
        if (mesh_args == nullptr || mesh_args_used + sizeof(kRecord) > kBlockSize) {
            driver_blocks.push_back(m_memory_allocator.CreateBuffer(
                {
                    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .size = kBlockSize,
                    .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                    .queueFamilyIndexCount = 0,
                    .pQueueFamilyIndices = nullptr,
                },
                Vulkan::MemoryUsage::Upload));
            mesh_args = &driver_blocks.back();
            mesh_args_used = 0;
            for (VkDeviceSize at = 0; at < kBlockSize; at += sizeof(kRecord)) {
                std::memcpy(mesh_args->Mapped().data() + at, kRecord.data(), sizeof(kRecord));
            }
            mesh_args->Flush();
        }
        end_render_pass();
        const VkMemoryBarrier written{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        };
        cmd.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                            written);
        const VkDeviceSize offset = std::exchange(mesh_args_used, mesh_args_used + sizeof(kRecord));
        cmd.CopyBuffer(source->vk_buffer, **mesh_args,
                       VkBufferCopy{source->offset, offset, sizeof(u32)});
        const VkMemoryBarrier copied{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
        };
        cmd.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0,
                            copied);
        return std::pair{**mesh_args, offset};
    };
    const auto is_integer = [&](const LiveBindings::Slot& slot) {
        const auto& slots =
            (slot.image ? bound_images : bound_textures)[static_cast<std::size_t>(slot.stage)];
        const auto* bound = slot.index < slots.size() ? &slots[slot.index] : nullptr;
        const auto* tex = live_texture(bound);
        if (tex == nullptr) {
            return false;
        }
        const Format format = (bound->view.flags & ViewHasFormat) != 0
                                  ? static_cast<Format>(bound->view.format)
                                  : tex->format;
        return IsIntegerFormat(format) || (slot.image && format == Format::RGB9E5F);
    };
    // Translates a program again when what is bound contradicts the last translation.
    const auto refresh_program = [&](ProgramEntry& prog) {
        constexpr u32 kMaxLiveTranslations = 16;
        if (prog.stages.empty() || prog.live_translations >= kMaxLiveTranslations) {
            return;
        }
        // shortcut: one set of input types per program; keep a module per set when a program is
        // drawn with several (after kMaxLiveTranslations the last one stays).
        bool new_inputs = false;
        for (u32 i = 0; i < prog.vertex_inputs.size(); ++i) {
            if ((prog.used_vertex_inputs >> i & 1) == 0) {
                continue;
            }
            const bool enabled = i < std::min(vertex_attribs.count, kMaxVertexAttribs) &&
                                 vertex_attribs.attribs[i].Enabled() &&
                                 vertex_attribs.attribs[i].StreamIndex() < vertex_streams.count;
            const auto type =
                enabled ? ToAttributeType(static_cast<Format>(vertex_attribs.attribs[i].format))
                        : Shader::AttributeType::Disabled;
            new_inputs |= std::exchange(prog.vertex_inputs[i], type) != type;
        }
        const bool stale =
            new_inputs || (prog.needs_live_bindings && prog.live_translations == 0) ||
            std::ranges::any_of(prog.null_constants,
                                [&](const LiveBindings::Constant& constant) {
                                    const auto [stage, index, offset] = constant;
                                    const u64 buffer = uniform_address(stage, index - 3U);
                                    const u64 value =
                                        buffer != 0 ? read_gpu(buffer + offset).value_or(0) : 0;
                                    return value != 0 && read_gpu(value).has_value();
                                }) ||
            std::ranges::any_of(prog.reflected_bindings, [&](const ReflectedBinding& rb) {
                const bool image = rb.kind == ReflectedBindingKind::StorageImage;
                const LiveBindings::Slot slot{rb.stage, image, rb.nvn_slot};
                return (image || rb.kind == ReflectedBindingKind::CombinedImageSampler) &&
                       rb.handle_program.empty() && !prog.integer_slots.contains(slot) &&
                       is_integer(slot);
            });
        if (!stale) {
            return;
        }
        ++prog.live_translations;
        prog.null_constants.clear();
        const LiveBindings live{uniform_address, read_gpu,            is_integer,
                                prog.pointers,   prog.null_constants, prog.integer_slots};
        TranslateProgram(prog, prog.stages, SavedControls{mem, prog.stages, prog.controls}, &live);
        // The translator does not ask about every slot: count all of them as answered.
        for (const auto& rb : prog.reflected_bindings) {
            const LiveBindings::Slot slot{
                rb.stage, rb.kind == ReflectedBindingKind::StorageImage, rb.nvn_slot};
            if ((slot.image || rb.kind == ReflectedBindingKind::CombinedImageSampler) &&
                is_integer(slot)) {
                prog.integer_slots.insert(slot);
            }
        }
    };

    auto prepare_draw = [&](DrawPrimitive mode, bool mesh = false) -> bool {
        if (program_id == 0 || program_id > m_programs.size() || !m_programs[program_id - 1].alive) {
            return false;
        }
        refresh_program(m_programs[program_id - 1]);
        const auto& prog = m_programs[program_id - 1];
        // Depth-only programs have no fragment shader.
        if (mesh ? !prog.ms_spirv : !prog.vs_spirv) {
            return false;
        }
        prepare_textures(prog);
        if (!ensure_render_pass()) {
            return false;
        }

        PipelineKey pkey{};
        pkey.vs_hash = prog.vs_hash;
        pkey.fs_hash = prog.fs_hash;
        pkey.num_colors = active_rp_key.num_colors;
        pkey.color_formats = active_rp_key.color_formats;
        pkey.depth_format = active_rp_key.depth_format;
        pkey.primitive_restart = primitive_restart;
        pkey.topology = mode;
        // State the draw does not use stays out of the key, or it would make needless pipelines.
        const u32 used_inputs = prog.stages.empty() ? ~0U : prog.used_vertex_inputs;
        for (u32 i = 0; i < std::min(vertex_attribs.count, kMaxVertexAttribs); ++i) {
            const auto& attrib = vertex_attribs.attribs[i];
            if ((used_inputs >> i & 1) != 0 && attrib.Enabled() &&
                attrib.StreamIndex() < vertex_streams.count) {
                pkey.attribs[i] = attrib;
                pkey.attrib_count = i + 1;
                pkey.streams[attrib.StreamIndex()] = vertex_streams.streams[attrib.StreamIndex()];
                pkey.stream_count = std::max(pkey.stream_count, attrib.StreamIndex() + 1);
            }
        }
        for (u32 i = 0; i < pkey.num_colors; ++i) {
            if ((color_state.blend_enable_mask >> i & 1) != 0) {
                pkey.blend[i] = blend_states[i];
            }
        }
        pkey.color = color_state;
        pkey.channel_mask = channel_mask_state;
        pkey.multisample = multisample_state;
        pkey.depth_stencil = depth_stencil_state;
        pkey.polygon = polygon_state;

        const VkPipelineLayout active_layout =
            prog.reflected_pipeline_layout ? *prog.reflected_pipeline_layout : *m_pipeline_layout;
        const VkDescriptorSetLayout active_dsl =
            prog.reflected_dsl ? *prog.reflected_dsl : *m_descriptor_set_layout;
        const VkPipeline pipe = GetOrCreateGraphicsPipeline(pkey, prog, active_rp, active_layout);
        if ((m_stats.direct_draws == 10 || m_stats.direct_draws == 500) &&
            std::getenv("DEKUBI_DIRECT_NVN_DUMP_FRAME") != nullptr) {
            std::string attr_s;
            for (u32 ai = 0; ai < pkey.attrib_count; ++ai) {
                if (pkey.attribs[ai].Enabled()) {
                    attr_s += fmt::format(" [{}:s={},f={},o={}]", ai, pkey.attribs[ai].StreamIndex(),
                                          pkey.attribs[ai].format, pkey.attribs[ai].relative_offset);
                }
            }
            std::string str_s;
            for (u32 si = 0; si < pkey.stream_count; ++si) {
                str_s += fmt::format(" s{}={}@{:#x}", si, pkey.streams[si].stride,
                                     vertex_buffers[si].first);
            }
            std::string rb_s;
            for (const auto& rb : prog.reflected_bindings) {
                const std::size_t st =
                    std::min<std::size_t>(static_cast<std::size_t>(rb.stage), kNumStages - 1);
                if (rb.kind == ReflectedBindingKind::UniformBuffer) {
                    const auto u = (rb.nvn_slot < bound_ubos[st].size()) ? bound_ubos[st][rb.nvn_slot]
                                                                         : std::pair<u64, u64>{0, 0};
                    std::array<f32, 4> f{};
                    if (auto res = LocateGpuAddress(u.first, sizeof(f))) {
                        const auto& pool = m_pools[res->pool_id - 1];
                        if (pool.alive && pool.guest_vaddr != 0) {
                            mem.ReadBytes(pool.guest_vaddr + res->offset, f.data(), sizeof(f));
                        }
                    }
                    rb_s += fmt::format(" UBO(st={},cb={},slot={},addr={:#x},sz={},f0..3={:.2f},{:.2f},{:.2f},{:.2f})",
                                        st, rb.cbuf_index, rb.nvn_slot, u.first, u.second, f[0],
                                        f[1], f[2], f[3]);
                } else if (rb.kind == ReflectedBindingKind::CombinedImageSampler) {
                    const auto tp = (rb.nvn_slot < bound_textures[st].size())
                                        ? bound_textures[st][rb.nvn_slot]
                                        : BoundTexture{};
                    rb_s += fmt::format(" TEX(st={},cb={},off={:#x},slot={},tid={},sid={})", st,
                                        rb.cbuf_index, rb.cbuf_offset, rb.nvn_slot, tp.first,
                                        tp.second);
                }
            }
            std::array<f32, 6> vf{};
            if (auto res = LocateGpuAddress(vertex_buffers[0].first, sizeof(vf))) {
                const auto& pool = m_pools[res->pool_id - 1];
                if (pool.alive && pool.guest_vaddr != 0) {
                    mem.ReadBytes(pool.guest_vaddr + res->offset, vf.data(), sizeof(vf));
                }
            }
            LOG_INFO(Render_Vulkan,
                     "DirectNVN [DRAW#10]: vp=({},{},{},{}) sc=({},{},{},{}) cull={} ff={} "
                     "dt={} dw={} df={} blendMask={:#x} cm={:#x} v0=({:.2f},{:.2f},{:.2f}) "
                     "rbs:{}",
                     viewport.x, viewport.y, viewport.width, viewport.height, scissor.offset.x,
                     scissor.offset.y, scissor.extent.width, scissor.extent.height,
                     pkey.polygon.cull_face, pkey.polygon.front_face,
                     pkey.depth_stencil.depth_test_enable, pkey.depth_stencil.depth_write_enable,
                     pkey.depth_stencil.depth_func, pkey.color.blend_enable_mask,
                     pkey.channel_mask.mask, vf[0], vf[1], vf[2], rb_s);
        }
        if (std::exchange(binds.pipeline, pipe) != pipe) {
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        }
        // With an upper left origin clip space y = +1 is the first row, as in Vulkan with a negative
        // height; this also keeps the guest's winding.
        VkViewport vk_viewport = viewport;
        if (upper_left_origin) {
            vk_viewport.y += vk_viewport.height;
            vk_viewport.height = -vk_viewport.height;
        }
        if (!binds.viewport ||
            std::memcmp(&*binds.viewport, &vk_viewport, sizeof(vk_viewport)) != 0) {
            binds.viewport = vk_viewport;
            cmd.SetViewport(0, vk_viewport);
        }
        if (!binds.scissor || std::memcmp(&*binds.scissor, &scissor, sizeof(scissor)) != 0) {
            binds.scissor = scissor;
            cmd.SetScissor(0, scissor);
        }
        if (binds.blend != blend_color) {
            binds.blend = blend_color;
            cmd.SetBlendConstants(blend_color.data());
        }

        // Bind vertex buffers via interval table.
        for (u32 i = 0; i < vertex_streams.count; ++i) {
            if (vertex_buffers[i].first != 0) {
                if (auto resolved = resolve_synced(vertex_buffers[i].first, vertex_buffers[i].second,
                                                   vertex_buffers[i].second)) {
                    const std::pair binding{resolved->vk_buffer, resolved->offset};
                    if (std::exchange(binds.vertex[i], binding) != binding) {
                        cmd.BindVertexBuffer(i, resolved->vk_buffer, resolved->offset);
                    }
                }
            }
        }

        // Allocate & update descriptor set via chained descriptor pools.
        vk::DescriptorSets dsets = AllocateDescriptorSet(active_dsl);
        const VkDescriptorSet dset = dsets[0];

        if (prog.reflected_dsl && !prog.reflected_bindings.empty()) {
            if (!write_descriptors(prog, dset)) {
                return false;
            }
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 0, dset, {});
            return true;
        }

        VkDescriptorBufferInfo ubo_info{*m_dummy_ubo, 0, 256};
        if (bound_ubo.first != 0 && bound_ubo.second > 0) {
            if (auto resolved = ResolveGpuAddress(bound_ubo.first, bound_ubo.second, mem)) {
                ubo_info = {resolved->vk_buffer, resolved->offset, bound_ubo.second};
            }
        }

        VkDescriptorImageInfo img_info{
            *m_dummy_sampler, *m_dummy_image_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        if (auto* const live = ReplayTexture(bound_tex_sampler.first)) {
            auto& stex = *live;
            img_info.imageView = GetTextureView(stex, {}, ViewUse::Sampled);
            img_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (bound_tex_sampler.second != 0 && bound_tex_sampler.second <= m_samplers.size() &&
                m_samplers[bound_tex_sampler.second - 1].alive) {
                img_info.sampler = m_samplers[bound_tex_sampler.second - 1].sampler;
            }
        }

        VkDescriptorBufferInfo ssbo_info{*m_dummy_ubo, 0, 256};
        if (bound_ssbo.first != 0 && bound_ssbo.second > 0) {
            if (auto resolved = ResolveGpuAddress(bound_ssbo.first, bound_ssbo.second, mem)) {
                NoteGpuWrite(m_pools[resolved->pool_id - 1], resolved->offset, bound_ssbo.second);
                ssbo_info = {resolved->vk_buffer, resolved->offset, bound_ssbo.second};
            }
        }

        const std::array<VkWriteDescriptorSet, 3> writes{{
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = dset,
                .dstBinding = 0,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .pImageInfo = nullptr,
                .pBufferInfo = &ubo_info,
                .pTexelBufferView = nullptr,
            },
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = dset,
                .dstBinding = 1,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &img_info,
                .pBufferInfo = nullptr,
                .pTexelBufferView = nullptr,
            },
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = dset,
                .dstBinding = 2,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo = nullptr,
                .pBufferInfo = &ssbo_info,
                .pTexelBufferView = nullptr,
            },
        }};
        m_device.GetLogical().UpdateDescriptorSets(writes, {});
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, *m_pipeline_layout, 0, dset, {});
        return true;
    };

    const auto full_barrier = [&] {
        cmd.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                            0,
                            VkMemoryBarrier{
                                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .pNext = nullptr,
                                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                .dstAccessMask =
                                    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                            });
    };
    const std::size_t count = handles.size();
    const auto execute = [&](const auto& self, const RecordedCommandList* list,
                             u32 depth) -> void {
        if (list == nullptr || list->dropped || depth > kMaxCallDepth) {
            RecordUnsupportedCall("submit of an unknown command list");
            return;
        }
        for (const auto& token : list->tokens) {
            std::visit(
                [&](const auto& t) {
                    using T = std::decay_t<decltype(t)>;
                    if constexpr (std::is_same_v<T, CmdCallCommands>) {
                        for (const auto& called : t.lists) {
                            self(self, called.get(), depth + 1);
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindImage>) {
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxTexSlots) {
                            bound_images[st][t.index] =
                                pool_texture(static_cast<u32>(t.handle & 0xFFFFFULL));
                        }
                    } else if constexpr (std::is_same_v<T, CmdClearBuffer>) {
                        end_render_pass();
                        const auto resolved = ResolveGpuAddress(t.address, t.size, mem);
                        if (resolved && t.size >= 4 && resolved->offset % 4 == 0) {
                            sync_guest_buffer(*resolved, t.size, true);
                            cmd.FillBuffer(resolved->vk_buffer, resolved->offset, t.size & ~3ULL,
                                           t.value);
                            full_barrier();
                        }
                    } else if constexpr (std::is_same_v<T, CmdClearTexture>) {
                        end_render_pass();
                        const BoundTexture bound{t.texture_id, 0, t.view};
                        auto* tex = live_texture(&bound);
                        if (tex == nullptr || tex->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
                            GetFormatBlock(tex->format).width != 1) {
                            RecordUnsupportedCall("nvnCommandBufferClearTexture(format)");
                        } else {
                            // shortcut: clears the whole level, not just the region. Upgrade when a
                            // game clears part of a texture.
                            const bool level = (t.view.flags & ViewHasLevels) != 0;
                            const bool layer = (t.view.flags & ViewHasLayers) != 0;
                            VkClearColorValue value{};
                            std::memcpy(value.float32, t.color.data(), sizeof(t.color));
                            TransitionTextureLayout(cmd, *tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                            cmd.ClearColorImage(
                                *tex->gpu->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, value,
                                VkImageSubresourceRange{
                                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                    .baseMipLevel =
                                        level ? std::min<u32>(t.view.min_level, tex->levels - 1) : 0U,
                                    .levelCount = 1,
                                    .baseArrayLayer =
                                        layer ? std::min<u32>(t.view.min_layer, tex->layers - 1) : 0U,
                                    .layerCount = 1,
                                });
                        }
                    } else if constexpr (std::is_same_v<T, CmdCopyTextureToBuffer>) {
                        end_render_pass();
                        const BoundTexture bound{t.src_texture_id, 0, t.src_view};
                        auto* tex = live_texture(&bound);
                        const u32 width = static_cast<u32>(std::max(0, t.region.width));
                        const u32 height = static_cast<u32>(std::max(0, t.region.height));
                        if (tex == nullptr || width == 0 || height == 0 || t.region.xoffset < 0 ||
                            t.region.yoffset < 0) {
                            RecordUnsupportedCall("nvnCommandBufferCopyTextureToBuffer(args)");
                        } else {
                            if (tex->gpu->packaged_size != 0) {
                                UploadPackagedTexture(cmd, *tex, mem, batch_transient_buffers);
                            }
                            const u32 level =
                                (t.src_view.flags & ViewHasLevels) != 0 ? u32{t.src_view.min_level} : 0U;
                            const u32 layer =
                                (t.src_view.flags & ViewHasLayers) != 0 ? u32{t.src_view.min_layer} : 0U;
                            const FormatBlock block = GetFormatBlock(tex->format);
                            // shortcut: ASTC texels arrive as they are stored here, not as ASTC.
                            // Encode them when a game reads such a texture back.
                            const u64 size =
                                IsAstc(tex->format)
                                    ? DecodedAstcSize(width, height, 1, IsBc3(tex->vk_format))
                                    : static_cast<u64>(Common::DivCeil(width, block.width)) *
                                          Common::DivCeil(height, block.height) * block.bytes;
                            const auto dst = ResolveGpuAddress(t.dst_address, size, mem);
                            if (dst) {
                                sync_guest_buffer(*dst, size, true);
                            }
                            if (dst && level < tex->levels && layer < tex->layers &&
                                static_cast<u32>(t.region.xoffset) + width <=
                                    std::max(1U, tex->width >> level) &&
                                static_cast<u32>(t.region.yoffset) + height <=
                                    std::max(1U, tex->height >> level)) {
                                TransitionTextureLayout(cmd, *tex,
                                                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                                cmd.CopyImageToBuffer(
                                    *tex->gpu->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    dst->vk_buffer,
                                    VkBufferImageCopy{
                                        .bufferOffset = dst->offset,
                                        .bufferRowLength = 0,
                                        .bufferImageHeight = 0,
                                        .imageSubresource =
                                            {(tex->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
                                                 ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                 : VK_IMAGE_ASPECT_COLOR_BIT,
                                             level, layer, 1},
                                        .imageOffset = {t.region.xoffset, t.region.yoffset, 0},
                                        .imageExtent = {width, height, 1},
                                    });
                                full_barrier();
                                m_stats.direct_copies++;
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdWriteMemory>) {
                        // shortcut: written when the list is submitted, not when the GPU gets here.
                        // Shaders see it only through ranges up to kMaxUnflushedCompare that the
                        // submission has not used before.
                        // Upgrade when a game reads GPU results right after polling one.
                        const u64 guest_vaddr =
                            t.address != 0 ? guest_address_of(t.address, t.is_counter ? 16U : 4U)
                                           : t.guest_vaddr;
                        if (guest_vaddr != 0 && t.is_counter) {
                            const u64 now = static_cast<u64>(
                                std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count());
                            // shortcut: no real queries; other counters only ever grow, so
                            // occlusion-tested geometry always draws. Upgrade when a game reads them.
                            mem.Write(guest_vaddr,
                                      std::array<u64, 2>{t.is_timestamp ? 0 : ++m_counter, now});
                        } else if (guest_vaddr != 0) {
                            mem.Write(guest_vaddr, t.value);
                        }
                    } else if constexpr (std::is_same_v<T, CmdSetBlendColor>) {
                        blend_color = t.color;
                    } else if constexpr (std::is_same_v<T, CmdSetDepthRange>) {
                        viewport.minDepth = std::clamp(t.near_z, 0.0f, 1.0f);
                        viewport.maxDepth = std::clamp(t.far_z, 0.0f, 1.0f);
                    } else if constexpr (std::is_same_v<T, CmdSetRenderEnable>) {
                        render_enabled = t.enable;
                    } else if constexpr (std::is_same_v<T, CmdSetRenderEnableConditional>) {
                        std::array<u64, 4> reports{};
                        const u64 guest_vaddr = guest_address_of(t.address, sizeof(reports));
                        render_enabled = guest_vaddr == 0 || !mem.Read(guest_vaddr, reports) ||
                                         (reports[0] == reports[2]) == t.if_equal;
                    } else if constexpr (std::is_same_v<T, CmdSetRasterizerDiscard>) {
                        rasterizer_discard = t.enable;
                    } else if constexpr (std::is_same_v<T, CmdSetPrimitiveRestart>) {
                        primitive_restart = t.enable;
                    } else if constexpr (std::is_same_v<T, CmdSetRenderTargets>) {
                        render_targets = t;
                        end_render_pass();
                        if (m_stats.direct_draws - part_begin >= kDrawsPerPart) {
                            submit(VK_NULL_HANDLE);
                            m_stats.direct_submits++;
                            started_parts.push_back(std::move(cmd_alloc));
                            cmd_alloc = AllocateCommandBuffer();
                            cmd = vk::CommandBuffer(cmd_alloc.get(), m_device.GetDispatchLoader());
                            begin();
                            binds = {};
                            part_begin = m_stats.direct_draws;
                        }
                        num_color_rts = std::min(t.num_colors, kMaxMrtAttachments);
                        for (u32 i = 0; i < num_color_rts; ++i) {
                            color_tex_ids[i] = t.color_texture_ids[i];
                        }
                        depth_tex_id = t.depth_texture_id;
                    } else if constexpr (std::is_same_v<T, CmdSetViewport>) {
                        viewport = {static_cast<f32>(t.x), static_cast<f32>(t.y),
                                    static_cast<f32>(t.width), static_cast<f32>(t.height),
                                    viewport.minDepth, viewport.maxDepth};
                    } else if constexpr (std::is_same_v<T, CmdSetScissor>) {
                        scissor = {{t.x, t.y},
                                   {static_cast<u32>(std::max(0, t.width)),
                                    static_cast<u32>(std::max(0, t.height))}};
                    } else if constexpr (std::is_same_v<T, CmdClearColor>) {
                        if (render_enabled && t.index < num_color_rts && ensure_render_pass()) {
                            VkClearAttachment att{};
                            att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                            att.colorAttachment = t.index;
                            std::memcpy(att.clearValue.color.float32, t.color.data(),
                                        sizeof(t.color));
                            const VkClearRect rect{
                                .rect = {{0, 0}, {fb_width, fb_height}},
                                .baseArrayLayer = 0,
                                .layerCount = 1,
                            };
                            cmd.ClearAttachments(att, rect);
                        }
                    } else if constexpr (std::is_same_v<T, CmdClearDepthStencil>) {
                        if (render_enabled && ensure_render_pass() && depth_tex_id != 0) {
                            VkImageAspectFlags clear_aspect = 0;
                            if (t.depth_mask) {
                                clear_aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
                            }
                            const auto* const depth = ReplayTexture(depth_tex_id);
                            if (t.stencil_mask != 0 && depth != nullptr &&
                                (depth->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0) {
                                clear_aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
                            }
                            if (clear_aspect != 0) {
                                VkClearAttachment att{};
                                att.aspectMask = clear_aspect;
                                att.clearValue.depthStencil.depth = t.depth;
                                att.clearValue.depthStencil.stencil = t.stencil;
                                const VkClearRect rect{
                                    .rect = {{0, 0}, {fb_width, fb_height}},
                                    .baseArrayLayer = 0,
                                    .layerCount = 1,
                                };
                                cmd.ClearAttachments(att, rect);
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindProgram>) {
                        program_id = t.program_id;
                    } else if constexpr (std::is_same_v<T, CmdBindVertexAttribState>) {
                        vertex_attribs = t;
                    } else if constexpr (std::is_same_v<T, CmdBindVertexStreamState>) {
                        vertex_streams = t;
                    } else if constexpr (std::is_same_v<T, CmdBindVertexBuffer>) {
                        if (t.index < kMaxVertexStreams) {
                            vertex_buffers[t.index] = {t.address, t.size};
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindUniformBuffer>) {
                        bound_ubo = {t.address, t.size};
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxSlots) {
                            bound_ubos[st][t.index] = {t.address, t.size};
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindStorageBuffer>) {
                        bound_ssbo = {t.address, t.size};
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxSlots) {
                            bound_ssbos[st][t.index] = {t.address, t.size};
                            driver_constants.reset();
                        }
                    } else if constexpr (std::is_same_v<T, CmdSetTexturePool>) {
                        bound_tex_pool_id = t.pool_id;
                    } else if constexpr (std::is_same_v<T, CmdSetSamplerPool>) {
                        bound_smp_pool_id = t.pool_id;
                    } else if constexpr (std::is_same_v<T, CmdBindTexture>) {
                        BoundTexture bound{t.texture_id, t.sampler_id, {}};
                        if (t.use_packed_handle) {
                            bound = packed_texture(static_cast<u32>(t.packed_handle));
                        }
                        bound_tex_sampler = bound;
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxTexSlots) {
                            bound_textures[st][t.index] = bound;
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindSeparateTexture>) {
                        BoundTexture bound =
                            pool_texture(static_cast<u32>(t.handle & 0xFFFFFULL));
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxTexSlots) {
                            bound.second = bound_textures[st][t.index].second;
                            bound_textures[st][t.index] = bound;
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindSeparateSampler>) {
                        u32 resolved_sid = 0;
                        const u32 smp_slot = static_cast<u32>((t.handle >> 20) & 0xFFFULL);
                        if (bound_smp_pool_id != 0 && bound_smp_pool_id <= m_sampler_pools.size() &&
                            m_sampler_pools[bound_smp_pool_id - 1].alive &&
                            smp_slot < m_sampler_pools[bound_smp_pool_id - 1].slots.size()) {
                            resolved_sid = m_sampler_pools[bound_smp_pool_id - 1].slots[smp_slot];
                        }
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxTexSlots) {
                            bound_textures[st][t.index].second = resolved_sid;
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindBlendState>) {
                        if (t.state.target < blend_states.size()) {
                            blend_states[t.state.target] = t.state;
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindColorState>) {
                        color_state = t.state;
                    } else if constexpr (std::is_same_v<T, CmdBindChannelMaskState>) {
                        channel_mask_state = t.state;
                    } else if constexpr (std::is_same_v<T, CmdBindMultisampleState>) {
                        multisample_state = t.state;
                    } else if constexpr (std::is_same_v<T, CmdBindDepthStencilState>) {
                        depth_stencil_state = t.state;
                    } else if constexpr (std::is_same_v<T, CmdBindPolygonState>) {
                        polygon_state = t.state;
                    } else if constexpr (std::is_same_v<T, CmdUpdateUniformBuffer>) {
                        if (!t.data.empty()) {
                            if (auto res = ResolveGpuAddress(t.dst_address, t.data.size(), mem)) {
                                end_render_pass();
                                vk::Buffer staging = m_memory_allocator.CreateBuffer(
                                    {
                                        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                        .pNext = nullptr,
                                        .flags = 0,
                                        .size = t.data.size(),
                                        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                        .queueFamilyIndexCount = 0,
                                        .pQueueFamilyIndices = nullptr,
                                    },
                                    Vulkan::MemoryUsage::Upload);
                                auto mapped = staging.Mapped();
                                if (mapped.size() >= t.data.size()) {
                                    const VkMemoryBarrier pre_mb{
                                        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                        .pNext = nullptr,
                                        .srcAccessMask = VK_ACCESS_UNIFORM_READ_BIT |
                                                         VK_ACCESS_SHADER_READ_BIT |
                                                         VK_ACCESS_TRANSFER_WRITE_BIT,
                                        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                    };
                                    cmd.PipelineBarrier(
                                        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
                                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                            VK_PIPELINE_STAGE_TRANSFER_BIT,
                                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, pre_mb, {}, {});
                                    std::memcpy(mapped.data(), t.data.data(), t.data.size());
                                    staging.Flush();
                                    // Mirror into guest CPU memory if host-visible so later
                                    // sync_guest_buffer passes never clobber GPU-updated UBOs.
                                    auto& dst_pool = m_pools[res->pool_id - 1];
                                    NoteGpuWrite(dst_pool, res->offset, t.data.size());
                                    if (dst_pool.alive && dst_pool.guest_vaddr != 0 &&
                                        !HasFlag(dst_pool.flags, MemoryPoolFlags::CpuNoAccess) &&
                                        res->offset <= dst_pool.size &&
                                        t.data.size() <= dst_pool.size - res->offset &&
                                        res->offset <= (std::numeric_limits<u64>::max)() -
                                                           dst_pool.guest_vaddr) {
                                        std::scoped_lock contents{ContentsLock(dst_pool)};
                                        mem.WriteBytes(dst_pool.guest_vaddr + res->offset,
                                                       t.data.data(), t.data.size());
                                        NoteCpuCopy(dst_pool, res->offset, t.data.size(), mem);
                                    }
                                    const VkBufferCopy copy{0, res->offset, t.data.size()};
                                    cmd.CopyBuffer(*staging, res->vk_buffer, copy);
                                    batch_transient_buffers.push_back(std::move(staging));
                                    const VkMemoryBarrier post_mb{
                                        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                        .pNext = nullptr,
                                        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                        .dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT |
                                                         VK_ACCESS_SHADER_READ_BIT,
                                    };
                                    cmd.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
                                                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                                        0, post_mb, {}, {});
                                    m_stats.direct_copies++;
                                }
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdDrawArrays>) {
                        if (render_enabled && !rasterizer_discard && t.count > 0 && t.first >= 0 && t.instance_count > 0 &&
                            set_draw_bases(0, t.base_instance) && prepare_draw(t.mode)) {
                            cmd.Draw(static_cast<u32>(t.count), static_cast<u32>(t.instance_count),
                                     static_cast<u32>(t.first), static_cast<u32>(t.base_instance));
                            m_stats.direct_draws++;
                        }
                    } else if constexpr (std::is_same_v<T, CmdDrawMeshTasks>) {
                        // shortcut: the first task index has no Vulkan equivalent, pass it as a
                        // driver constant when a game uses one.
                        if (t.first != 0) {
                            RecordUnsupportedCall("nvnCommandBufferDrawMeshTasks(first)");
                        }
                        if (t.indirect != 0) {
                            const auto args = render_enabled && !rasterizer_discard
                                                  ? mesh_indirect_args(t.indirect)
                                                  : std::nullopt;
                            if (args && prepare_draw(DrawPrimitive::Triangles, true)) {
                                cmd.DrawMeshTasksIndirectEXT(args->first, args->second, 1,
                                                             sizeof(VkDrawMeshTasksIndirectCommandEXT));
                                m_stats.direct_draws++;
                            }
                        } else if (render_enabled && !rasterizer_discard && t.count > 0 &&
                                   prepare_draw(DrawPrimitive::Triangles, true)) {
                            cmd.DrawMeshTasksEXT(t.count, 1, 1);
                            m_stats.direct_draws++;
                        }
                    } else if constexpr (std::is_same_v<T, CmdDrawElements>) {
                        // shortcut: an indirect draw's bases stay 0 here, patch c[0] on the GPU when
                        // a shader of an indirect draw reads them.
                        if (render_enabled && !rasterizer_discard &&
                            (t.indirect != 0 || (t.count > 0 && t.instance_count > 0)) &&
                            set_draw_bases(t.base_vertex, t.base_instance) &&
                            prepare_draw(t.mode)) {
                            const VkIndexType vk_idx =
                                t.index_type == IndexType::UnsignedInt
                                    ? VK_INDEX_TYPE_UINT32
                                    : (t.index_type == IndexType::UnsignedByte
                                           ? VK_INDEX_TYPE_UINT8_EXT
                                           : VK_INDEX_TYPE_UINT16);
                            const u64 elem_size =
                                t.index_type == IndexType::UnsignedInt
                                    ? 4
                                    : (t.index_type == IndexType::UnsignedByte ? 1 : 2);
                            if (t.indirect != 0) {
                                const auto args = ResolveGpuAddress(
                                    t.indirect, sizeof(VkDrawIndexedIndirectCommand), mem);
                                const auto indices = ResolveGpuAddress(t.index_buffer, elem_size, mem);
                                if (args && indices) {
                                    // shortcut: the GPU knows the index count, so only the first
                                    // 4 MiB of CPU-written indices are uploaded.
                                    sync_guest_buffer(
                                        *indices,
                                        std::min<u64>(m_pools[indices->pool_id - 1].size -
                                                          indices->offset,
                                                      4ULL * 1024ULL * 1024ULL));
                                    cmd.BindIndexBuffer(indices->vk_buffer, indices->offset,
                                                        vk_idx);
                                    cmd.DrawIndexedIndirect(args->vk_buffer, args->offset, 1,
                                                            sizeof(VkDrawIndexedIndirectCommand));
                                    m_stats.direct_draws++;
                                }
                            } else if (auto resolved = resolve_synced(
                                           t.index_buffer, static_cast<u64>(t.count) * elem_size,
                                           static_cast<u64>(t.count) * elem_size)) {
                                cmd.BindIndexBuffer(resolved->vk_buffer, resolved->offset, vk_idx);
                                cmd.DrawIndexed(static_cast<u32>(t.count),
                                                static_cast<u32>(t.instance_count), 0,
                                                t.base_vertex, static_cast<u32>(t.base_instance));
                                m_stats.direct_draws++;
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdCopyBufferToTexture>) {
                        end_render_pass();
                        const BoundTexture bound{t.dst_texture_id, 0, t.dst_view};
                        auto* dst = live_texture(&bound);
                        if (dst == nullptr || t.region.xoffset < 0 || t.region.yoffset < 0 ||
                            t.region.zoffset < 0) {
                            return;
                        }
                        const u32 mip =
                            (t.dst_view.flags & ViewHasLevels) != 0 ? u32{t.dst_view.min_level} : 0U;
                        if (mip >= dst->levels) {
                            return;
                        }
                        const u32 mip_width = std::max(1U, dst->width >> mip);
                        const u32 mip_height = std::max(1U, dst->height >> mip);
                        const u32 w =
                            t.region.width > 0 ? static_cast<u32>(t.region.width) : mip_width;
                        const u32 h =
                            t.region.height > 0 ? static_cast<u32>(t.region.height) : mip_height;
                        const bool is_3d = dst->target == TextureTarget::Target3D;
                        const u32 slices = static_cast<u32>(std::max(1, t.region.depth));
                        const u32 first_slice =
                            static_cast<u32>(t.region.zoffset) +
                            ((t.dst_view.flags & ViewHasLayers) != 0 ? u32{t.dst_view.min_layer} : 0U);
                        const u32 max_slices =
                            is_3d ? std::max(1U, dst->depth >> mip) : dst->layers;
                        const u32 xoff = static_cast<u32>(t.region.xoffset);
                        const u32 yoff = static_cast<u32>(t.region.yoffset);
                        if (xoff > mip_width || w > mip_width - xoff || yoff > mip_height ||
                            h > mip_height - yoff || first_slice >= max_slices ||
                            slices > max_slices - first_slice) {
                            return;
                        }
                        const FormatBlock block = GetFormatBlock(dst->format);
                        const u64 guest_bytes = static_cast<u64>(Common::DivCeil(w, block.width)) *
                                                Common::DivCeil(h, block.height) * block.bytes *
                                                slices;
                        const auto resolved = ResolveGpuAddress(t.src_address, guest_bytes, mem);
                        if (!resolved) {
                            return;
                        }
                        VkBuffer src_buffer = resolved->vk_buffer;
                        u64 src_offset = resolved->offset;
                        u32 astc_bw = 0;
                        u32 astc_bh = 0;
                        if (GetAstcBlockDimensions(dst->format, astc_bw, astc_bh)) {
                            const auto& pool = m_pools[resolved->pool_id - 1];
                            const bool bc3 = IsBc3(dst->vk_format);
                            if (bc3 && !CoversBc3Blocks(xoff, yoff, w, h, mip_width, mip_height)) {
                                RecordUnsupportedCall("ASTC texels copied across BC3 blocks");
                                return;
                            }
                            const u64 host_bytes = DecodedAstcSize(w, h, slices, bc3);
                            std::vector<u8> astc_src(static_cast<std::size_t>(guest_bytes));
                            if (host_bytes > 256ULL * 1024ULL * 1024ULL || pool.guest_vaddr == 0 ||
                                !mem.ReadBytes(pool.guest_vaddr + resolved->offset, astc_src.data(),
                                               astc_src.size())) {
                                return;
                            }
                            vk::Buffer staging = m_memory_allocator.CreateBuffer(
                                {
                                    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                    .pNext = nullptr,
                                    .flags = 0,
                                    .size = host_bytes,
                                    .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                    .queueFamilyIndexCount = 0,
                                    .pQueueFamilyIndices = nullptr,
                                },
                                Vulkan::MemoryUsage::Upload);
                            auto mapped = staging.Mapped();
                            if (mapped.size() < host_bytes) {
                                return;
                            }
                            DecodeAstc(
                                astc_src, w, h, slices, astc_bw, astc_bh, bc3,
                                std::span<u8>(reinterpret_cast<u8*>(mapped.data()),
                                              static_cast<std::size_t>(host_bytes)));
                            staging.Flush();
                            src_buffer = *staging;
                            src_offset = 0;
                            batch_transient_buffers.push_back(std::move(staging));
                        } else {
                            sync_guest_buffer(*resolved, guest_bytes);
                        }
                        TransitionTextureLayout(cmd, *dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                        const VkBufferImageCopy region{
                            .bufferOffset = src_offset,
                            .bufferRowLength = 0,
                            .bufferImageHeight = 0,
                            .imageSubresource =
                                {
                                    .aspectMask = IsDepthFormat(dst->format)
                                                      ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                      : VK_IMAGE_ASPECT_COLOR_BIT,
                                    .mipLevel = mip,
                                    .baseArrayLayer = is_3d ? 0U : first_slice,
                                    .layerCount = is_3d ? 1U : slices,
                                },
                            .imageOffset = {t.region.xoffset, t.region.yoffset,
                                            is_3d ? static_cast<s32>(first_slice) : 0},
                            .imageExtent = {w, h, is_3d ? slices : 1U},
                        };
                        cmd.CopyBufferToImage(src_buffer, *dst->gpu->image,
                                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, region);
                        TransitionTextureLayout(cmd, *dst,
                                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                        m_stats.direct_copies++;
                    } else if constexpr (std::is_same_v<T, CmdCopyBufferToBuffer>) {
                        end_render_pass();
                        auto src = ResolveGpuAddress(t.src_address, t.size, mem);
                        auto dst = ResolveGpuAddress(t.dst_address, t.size, mem);
                        if (src && dst && t.size > 0) {
                            sync_guest_buffer(*src, t.size);
                            sync_guest_buffer(*dst, t.size, true);
                            const VkBufferCopy copy{src->offset, dst->offset, t.size};
                            cmd.CopyBuffer(src->vk_buffer, dst->vk_buffer, copy);
                            m_stats.direct_copies++;
                        }
                    } else if constexpr (std::is_same_v<T, CmdCopyTextureToTexture>) {
                        auto* const live_src = ReplayTexture(t.src_texture_id);
                        auto* const live_dst = ReplayTexture(t.dst_texture_id);
                        if (live_src != nullptr && live_dst != nullptr) {
                            auto& src = *live_src;
                            auto& dst = *live_dst;
                            if (t.src_mip < src.levels &&
                                t.dst_mip < dst.levels && t.src_layer < src.layers &&
                                t.dst_layer < dst.layers && t.src_region.width > 0 &&
                                t.src_region.height > 0 && t.dst_region.width > 0 &&
                                t.dst_region.height > 0 && t.src_region.xoffset >= 0 &&
                                t.src_region.yoffset >= 0 && t.dst_region.xoffset >= 0 &&
                                t.dst_region.yoffset >= 0) {
                                const u32 src_mw = (std::max)(1U, src.width >> t.src_mip);
                                const u32 src_mh = (std::max)(1U, src.height >> t.src_mip);
                                const u32 dst_mw = (std::max)(1U, dst.width >> t.dst_mip);
                                const u32 dst_mh = (std::max)(1U, dst.height >> t.dst_mip);
                                const u32 sx = static_cast<u32>(t.src_region.xoffset);
                                const u32 sy = static_cast<u32>(t.src_region.yoffset);
                                const u32 sw = static_cast<u32>(t.src_region.width);
                                const u32 sh = static_cast<u32>(t.src_region.height);
                                const u32 dx = static_cast<u32>(t.dst_region.xoffset);
                                const u32 dy = static_cast<u32>(t.dst_region.yoffset);
                                const u32 dw = static_cast<u32>(t.dst_region.width);
                                const u32 dh = static_cast<u32>(t.dst_region.height);
                                if (sx <= src_mw && sw <= src_mw - sx && sy <= src_mh &&
                                    sh <= src_mh - sy && dx <= dst_mw && dw <= dst_mw - dx &&
                                    dy <= dst_mh && dh <= dst_mh - dy) {
                                    const bool same_size = sw == dw && sh == dh;
                                    if ((IsAstc(dst.format) && IsBc3(dst.vk_format)) &&
                                        (!same_size || src.vk_format != dst.vk_format ||
                                         !CoversBc3Blocks(sx, sy, sw, sh, src_mw, src_mh) ||
                                         !CoversBc3Blocks(dx, dy, dw, dh, dst_mw, dst_mh))) {
                                        RecordUnsupportedCall("ASTC texture copied across BC3 blocks");
                                        return;
                                    }
                                    end_render_pass();
                                    if (src.gpu->packaged_size != 0) {
                                        UploadPackagedTexture(cmd, src, mem,
                                                              batch_transient_buffers);
                                    }
                                    const bool one_image = src.gpu == dst.gpu;
                                    if (one_image && t.src_mip == t.dst_mip &&
                                        t.src_layer == t.dst_layer && sx == dx && sy == dy &&
                                        same_size) {
                                        return; // the texels are there already
                                    }
                                    const VkImageLayout src_layout =
                                        one_image ? VK_IMAGE_LAYOUT_GENERAL
                                                  : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                                    const VkImageLayout dst_layout =
                                        one_image ? VK_IMAGE_LAYOUT_GENERAL
                                                  : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                                    if (one_image) {
                                        full_barrier(); // the layout may stay the same
                                    }
                                    TransitionTextureLayout(cmd, src, src_layout);
                                    TransitionTextureLayout(cmd, dst, dst_layout);
                                    const VkImageAspectFlags src_asp =
                                        (src.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
                                            ? VK_IMAGE_ASPECT_DEPTH_BIT
                                            : VK_IMAGE_ASPECT_COLOR_BIT;
                                    const VkImageAspectFlags dst_asp =
                                        (dst.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
                                            ? VK_IMAGE_ASPECT_DEPTH_BIT
                                            : VK_IMAGE_ASPECT_COLOR_BIT;
                                    if (same_size && src.vk_format == dst.vk_format &&
                                        src_asp == dst_asp) {
                                        const VkImageCopy copy{
                                            .srcSubresource = {src_asp, t.src_mip, t.src_layer, 1},
                                            .srcOffset = {t.src_region.xoffset,
                                                          t.src_region.yoffset, 0},
                                            .dstSubresource = {dst_asp, t.dst_mip, t.dst_layer, 1},
                                            .dstOffset = {t.dst_region.xoffset,
                                                          t.dst_region.yoffset, 0},
                                            .extent = {sw, sh, 1},
                                        };
                                        cmd.CopyImage(*src.gpu->image,
                                                      src_layout,
                                                      *dst.gpu->image,
                                                      dst_layout, copy);
                                    } else if (src_asp == VK_IMAGE_ASPECT_COLOR_BIT &&
                                               dst_asp == VK_IMAGE_ASPECT_COLOR_BIT) {
                                        const VkImageBlit blit{
                                            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,
                                                               t.src_mip, t.src_layer, 1},
                                            .srcOffsets = {{t.src_region.xoffset,
                                                            t.src_region.yoffset, 0},
                                                           {t.src_region.xoffset +
                                                                t.src_region.width,
                                                            t.src_region.yoffset +
                                                                t.src_region.height,
                                                            1}},
                                            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,
                                                               t.dst_mip, t.dst_layer, 1},
                                            .dstOffsets = {{t.dst_region.xoffset,
                                                            t.dst_region.yoffset, 0},
                                                           {t.dst_region.xoffset +
                                                                t.dst_region.width,
                                                            t.dst_region.yoffset +
                                                                t.dst_region.height,
                                                            1}},
                                        };
                                        cmd.BlitImage(*src.gpu->image,
                                                      src_layout,
                                                      *dst.gpu->image,
                                                      dst_layout, blit,
                                                      VK_FILTER_LINEAR);
                                    }
                                    if (one_image) {
                                        full_barrier();
                                    }
                                    m_stats.direct_copies++;
                                }
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdBarrier>) {
                        end_render_pass();
                        const VkMemoryBarrier mb{
                            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .pNext = nullptr,
                            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                        };
                        cmd.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, mb);
                    } else if constexpr (std::is_same_v<T, CmdPushComputeConstants>) {
                        if (t.offset <= compute_push.size() &&
                            t.data.size() <= compute_push.size() - t.offset) {
                            std::ranges::copy(t.data, compute_push.begin() + t.offset);
                        }
                    } else if constexpr (std::is_same_v<T, CmdDispatchCompute>) {
                        end_render_pass();
                        // shortcut: 0 for indirect dispatches, read the buffer if a shader uses it.
                        compute_groups = {t.groups_x, t.groups_y, t.groups_z};
                        const bool has_program = program_id != 0 &&
                                                 program_id <= m_programs.size() &&
                                                 m_programs[program_id - 1].alive;
                        if (has_program) {
                            refresh_program(m_programs[program_id - 1]);
                        }
                        if (has_program && m_programs[program_id - 1].cs_spirv) {
                            prepare_textures(m_programs[program_id - 1]);
                            const auto& prog = m_programs[program_id - 1];
                            const VkPipelineLayout comp_layout =
                                prog.reflected_pipeline_layout ? *prog.reflected_pipeline_layout
                                                               : *m_pipeline_layout;
                            const VkDescriptorSetLayout comp_dsl =
                                prog.reflected_dsl ? *prog.reflected_dsl : *m_descriptor_set_layout;
                            const VkPipeline pipe = GetOrCreateComputePipeline(prog, comp_layout);
                            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipe);

                            vk::DescriptorSets dsets = AllocateDescriptorSet(comp_dsl);
                            const VkDescriptorSet dset = dsets[0];

                            VkDescriptorBufferInfo ubo_info{*m_dummy_ubo, 0, 256};
                            if (bound_ubo.first != 0 && bound_ubo.second > 0) {
                                if (auto res = ResolveGpuAddress(bound_ubo.first, bound_ubo.second, mem)) {
                                    ubo_info = {res->vk_buffer, res->offset, bound_ubo.second};
                                }
                            }
                            VkDescriptorImageInfo img_info{
                                *m_dummy_sampler, *m_dummy_image_view,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                            VkDescriptorBufferInfo ssbo_info{*m_dummy_ubo, 0, 256};
                            if (bound_ssbo.first != 0 && bound_ssbo.second > 0) {
                                if (auto res =
                                        ResolveGpuAddress(bound_ssbo.first, bound_ssbo.second, mem)) {
                                    NoteGpuWrite(m_pools[res->pool_id - 1], res->offset,
                                                 bound_ssbo.second);
                                    ssbo_info = {res->vk_buffer, res->offset, bound_ssbo.second};
                                }
                            }
                            if (prog.reflected_dsl && !prog.reflected_bindings.empty()) {
                                if (!write_descriptors(prog, dset)) {
                                    return;
                                }
                            } else {
                                const std::array<VkWriteDescriptorSet, 3> writes{{
                                    {
                                        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .pNext = nullptr,
                                        .dstSet = dset,
                                        .dstBinding = 0,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                        .pImageInfo = nullptr,
                                        .pBufferInfo = &ubo_info,
                                        .pTexelBufferView = nullptr,
                                    },
                                    {
                                        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .pNext = nullptr,
                                        .dstSet = dset,
                                        .dstBinding = 1,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType =
                                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                        .pImageInfo = &img_info,
                                        .pBufferInfo = nullptr,
                                        .pTexelBufferView = nullptr,
                                    },
                                    {
                                        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .pNext = nullptr,
                                        .dstSet = dset,
                                        .dstBinding = 2,
                                        .dstArrayElement = 0,
                                        .descriptorCount = 1,
                                        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                        .pImageInfo = nullptr,
                                        .pBufferInfo = &ssbo_info,
                                        .pTexelBufferView = nullptr,
                                    },
                                }};
                                m_device.GetLogical().UpdateDescriptorSets(writes, {});
                            }
                            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, comp_layout, 0,
                                                   dset, {});
                            if (t.indirect == 0) {
                                cmd.Dispatch(t.groups_x, t.groups_y, t.groups_z);
                            } else if (const auto args = ResolveGpuAddress(t.indirect, 12, mem)) {
                                cmd.DispatchIndirect(args->vk_buffer, args->offset);
                            }
                            m_stats.direct_dispatches++;
                        }
                    }
                },
                token);
        }
    };
    for (std::size_t h_idx = 0; h_idx < count; ++h_idx) {
        execute(execute, FindList(handles[h_idx]).get(), 0);
    }

    end_render_pass();
    for (auto& pool : m_pools) {
        std::scoped_lock contents{ContentsLock(pool)};
        const bool gpu_changed = std::exchange(pool.gpu_changed, false);
        if ((std::exchange(pool.changed, false) || gpu_changed) && pool.read_end != 0) {
            RecordReadBack(cmd, pool, pool.read_begin, pool.read_end);
            // From here on, a flush belongs to the next copy.
            pool.read_tick = submission_tick;
            if (auto sent = pool.sent.extract(kNextTick)) {
                sent.key() = submission_tick;
                pool.sent.insert(std::move(sent));
            }
        }
    }
    vk::Fence fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    submit(*fence);
    submitted = true;

    std::ranges::move(driver_blocks, std::back_inserter(batch_transient_buffers));
    AddInFlight(queue, SubmittedBatch{
        .tick = submission_tick,
        .fence = std::make_shared<vk::Fence>(std::move(fence)),
        .cmdbuf_alloc = std::move(cmd_alloc),
        .started_parts = std::move(started_parts),
        .transient_buffers = std::move(batch_transient_buffers),
    });
    m_stats.direct_submits++;
}

// --- Format & Enum Conversions ---

VkFormat DirectNvnRuntime::ToVkFormat(Format fmt) {
    switch (fmt) {
    case Format::R8:
        return VK_FORMAT_R8_UNORM;
    case Format::R8SN:
        return VK_FORMAT_R8_SNORM;
    case Format::R8UI:
        return VK_FORMAT_R8_UINT;
    case Format::R8I:
        return VK_FORMAT_R8_SINT;
    case Format::R16F:
        return VK_FORMAT_R16_SFLOAT;
    case Format::R16:
        return VK_FORMAT_R16_UNORM;
    case Format::R16SN:
        return VK_FORMAT_R16_SNORM;
    case Format::R16UI:
        return VK_FORMAT_R16_UINT;
    case Format::R16I:
        return VK_FORMAT_R16_SINT;
    case Format::R32F:
        return VK_FORMAT_R32_SFLOAT;
    case Format::R32UI:
        return VK_FORMAT_R32_UINT;
    case Format::R32I:
        return VK_FORMAT_R32_SINT;
    case Format::RG8:
        return VK_FORMAT_R8G8_UNORM;
    case Format::RG8SN:
        return VK_FORMAT_R8G8_SNORM;
    case Format::RG8UI:
        return VK_FORMAT_R8G8_UINT;
    case Format::RG8I:
        return VK_FORMAT_R8G8_SINT;
    case Format::RG16F:
        return VK_FORMAT_R16G16_SFLOAT;
    case Format::RG16:
        return VK_FORMAT_R16G16_UNORM;
    case Format::RG16SN:
        return VK_FORMAT_R16G16_SNORM;
    case Format::RG16UI:
        return VK_FORMAT_R16G16_UINT;
    case Format::RG16I:
        return VK_FORMAT_R16G16_SINT;
    case Format::RG32F:
        return VK_FORMAT_R32G32_SFLOAT;
    case Format::RG32UI:
        return VK_FORMAT_R32G32_UINT;
    case Format::RG32I:
        return VK_FORMAT_R32G32_SINT;
    case Format::RGB8:
        return VK_FORMAT_R8G8B8_UNORM;
    case Format::RGB8SN:
        return VK_FORMAT_R8G8B8_SNORM;
    case Format::RGB8UI:
        return VK_FORMAT_R8G8B8_UINT;
    case Format::RGB8I:
        return VK_FORMAT_R8G8B8_SINT;
    case Format::RGB16F:
        return VK_FORMAT_R16G16B16_SFLOAT;
    case Format::RGB16:
        return VK_FORMAT_R16G16B16_UNORM;
    case Format::RGB16SN:
        return VK_FORMAT_R16G16B16_SNORM;
    case Format::RGB16UI:
        return VK_FORMAT_R16G16B16_UINT;
    case Format::RGB16I:
        return VK_FORMAT_R16G16B16_SINT;
    case Format::RGB32F:
        return VK_FORMAT_R32G32B32_SFLOAT;
    case Format::RGB32UI:
        return VK_FORMAT_R32G32B32_UINT;
    case Format::RGB32I:
        return VK_FORMAT_R32G32B32_SINT;
    case Format::RGBA8:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case Format::RGBA8SN:
        return VK_FORMAT_R8G8B8A8_SNORM;
    case Format::RGBA8UI:
        return VK_FORMAT_R8G8B8A8_UINT;
    case Format::RGBA8I:
        return VK_FORMAT_R8G8B8A8_SINT;
    case Format::RGBA16:
        return VK_FORMAT_R16G16B16A16_UNORM;
    case Format::RGBA16SN:
        return VK_FORMAT_R16G16B16A16_SNORM;
    case Format::RGBA16UI:
        return VK_FORMAT_R16G16B16A16_UINT;
    case Format::RGBA16I:
        return VK_FORMAT_R16G16B16A16_SINT;
    case Format::RGBA32UI:
        return VK_FORMAT_R32G32B32A32_UINT;
    case Format::RGBA32I:
        return VK_FORMAT_R32G32B32A32_SINT;
    case Format::RGBA8_SRGB:
        return VK_FORMAT_R8G8B8A8_SRGB;
    case Format::RGBA16F:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case Format::RGBA32F:
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    case Format::BGRA8:
        return VK_FORMAT_B8G8R8A8_UNORM;
    case Format::BGRA8_SRGB:
        return VK_FORMAT_B8G8R8A8_SRGB;
    case Format::Depth16:
        return VK_FORMAT_D16_UNORM;
    case Format::Depth24:
        return VK_FORMAT_X8_D24_UNORM_PACK32;
    case Format::Depth32F:
        return VK_FORMAT_D32_SFLOAT;
    case Format::Depth24Stencil8:
        return VK_FORMAT_D24_UNORM_S8_UINT;
    case Format::Depth32FStencil8:
        return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case Format::RGB565:
        return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case Format::RGB10A2:
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case Format::RGB10A2UI:
        return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case Format::RGB10A2SN:
        return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case Format::R11G11B10F:
        return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case Format::RGB9E5F:
        return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case Format::RGB_DXT1:
        return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
    case Format::RGBA_DXT1:
        return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case Format::RGBA_DXT3:
        return VK_FORMAT_BC2_UNORM_BLOCK;
    case Format::RGBA_DXT5:
        return VK_FORMAT_BC3_UNORM_BLOCK;
    case Format::RGB_DXT1_SRGB:
        return VK_FORMAT_BC1_RGB_SRGB_BLOCK;
    case Format::RGBA_DXT1_SRGB:
        return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case Format::RGBA_DXT3_SRGB:
        return VK_FORMAT_BC2_SRGB_BLOCK;
    case Format::RGBA_DXT5_SRGB:
        return VK_FORMAT_BC3_SRGB_BLOCK;
    case Format::RGTC1_UNORM:
        return VK_FORMAT_BC4_UNORM_BLOCK;
    case Format::RGTC1_SNORM:
        return VK_FORMAT_BC4_SNORM_BLOCK;
    case Format::RGTC2_UNORM:
        return VK_FORMAT_BC5_UNORM_BLOCK;
    case Format::RGTC2_SNORM:
        return VK_FORMAT_BC5_SNORM_BLOCK;
    case Format::BPTC_UNORM:
        return VK_FORMAT_BC7_UNORM_BLOCK;
    case Format::BPTC_SRGB:
        return VK_FORMAT_BC7_SRGB_BLOCK;
    case Format::BPTC_UFLOAT:
        return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case Format::BPTC_SFLOAT:
        return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    default: {
        const u32 raw = static_cast<u32>(fmt);
        // ASTC: decoded in software. TextureInitialize may store it as BC3 instead.
        if (raw >= 121U && raw <= 134U) {
            return VK_FORMAT_R8G8B8A8_UNORM;
        }
        if (raw >= 135U && raw <= 148U) {
            return VK_FORMAT_R8G8B8A8_SRGB;
        }
        return VK_FORMAT_UNDEFINED;
    }
    }
}

u32 DirectNvnRuntime::BytesPerPixel(Format fmt) {
    // Plain formats up to RGBA32I are ordered by channel count, then size.
    const u32 raw = static_cast<u32>(fmt);
    if (raw >= 1 && raw <= 48) {
        constexpr std::array<std::pair<u32, u32>, 12> last_and_bytes{{{4, 1},
                                                                      {9, 2},
                                                                      {12, 4},
                                                                      {16, 2},
                                                                      {21, 4},
                                                                      {24, 8},
                                                                      {28, 3},
                                                                      {33, 6},
                                                                      {36, 12},
                                                                      {40, 4},
                                                                      {45, 8},
                                                                      {48, 16}}};
        for (const auto& [last, bytes] : last_and_bytes) {
            if (raw <= last) {
                return bytes;
            }
        }
    }
    switch (fmt) {
    case Format::RGB565:
    case Format::Depth16:
        return 2;
    case Format::RGBA8_SRGB:
    case Format::BGRA8:
    case Format::BGRA8_SRGB:
    case Format::RGB10A2:
    case Format::RGB10A2UI:
    case Format::R11G11B10F:
    case Format::RGB9E5F:
    case Format::Depth32F:
    case Format::Depth24Stencil8:
        return 4;
    case Format::Depth32FStencil8:
        return 8;
    default:
        return 4;
    }
}

bool DirectNvnRuntime::IsDepthFormat(Format fmt) {
    return fmt == Format::Depth16 || fmt == Format::Depth24 || fmt == Format::Depth32F ||
           fmt == Format::Depth24Stencil8 || fmt == Format::Depth32FStencil8;
}

VkPrimitiveTopology DirectNvnRuntime::ToVkTopology(DrawPrimitive mode) {
    switch (mode) {
    case DrawPrimitive::Points:
        return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case DrawPrimitive::Lines:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case DrawPrimitive::LineStrip:
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case DrawPrimitive::TriangleStrip:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case DrawPrimitive::TriangleFan:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case DrawPrimitive::Triangles:
    default:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

VkCompareOp DirectNvnRuntime::ToVkCompareOp(CompareFunc fn) {
    switch (fn) {
    case CompareFunc::Never:
        return VK_COMPARE_OP_NEVER;
    case CompareFunc::Less:
        return VK_COMPARE_OP_LESS;
    case CompareFunc::Equal:
        return VK_COMPARE_OP_EQUAL;
    case CompareFunc::LEqual:
        return VK_COMPARE_OP_LESS_OR_EQUAL;
    case CompareFunc::Greater:
        return VK_COMPARE_OP_GREATER;
    case CompareFunc::NotEqual:
        return VK_COMPARE_OP_NOT_EQUAL;
    case CompareFunc::GEqual:
        return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case CompareFunc::Always:
    default:
        return VK_COMPARE_OP_ALWAYS;
    }
}

VkBlendFactor DirectNvnRuntime::ToVkBlendFactor(BlendFunc fn) {
    switch (fn) {
    case BlendFunc::Zero:
        return VK_BLEND_FACTOR_ZERO;
    case BlendFunc::One:
        return VK_BLEND_FACTOR_ONE;
    case BlendFunc::SrcColor:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case BlendFunc::OneMinusSrcColor:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case BlendFunc::SrcAlpha:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case BlendFunc::OneMinusSrcAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case BlendFunc::DstAlpha:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case BlendFunc::OneMinusDstAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case BlendFunc::DstColor:
        return VK_BLEND_FACTOR_DST_COLOR;
    case BlendFunc::OneMinusDstColor:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case BlendFunc::SrcAlphaSaturate:
        return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case BlendFunc::ConstantColor:
        return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case BlendFunc::OneMinusConstantColor:
        return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case BlendFunc::ConstantAlpha:
        return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case BlendFunc::OneMinusConstantAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    // shortcut: second-source factors blend as ONE, add them when a game uses dual-source blending
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp DirectNvnRuntime::ToVkBlendOp(BlendEquation eq) {
    switch (eq) {
    case BlendEquation::Sub:
        return VK_BLEND_OP_SUBTRACT;
    case BlendEquation::ReverseSub:
        return VK_BLEND_OP_REVERSE_SUBTRACT;
    case BlendEquation::Min:
        return VK_BLEND_OP_MIN;
    case BlendEquation::Max:
        return VK_BLEND_OP_MAX;
    case BlendEquation::Add:
    default:
        return VK_BLEND_OP_ADD;
    }
}

VkCullModeFlags DirectNvnRuntime::ToVkCullMode(Face face) {
    switch (face) {
    case Face::Front:
        return VK_CULL_MODE_FRONT_BIT;
    case Face::Back:
        return VK_CULL_MODE_BACK_BIT;
    case Face::FrontAndBack:
        return VK_CULL_MODE_FRONT_AND_BACK;
    case Face::None:
    default:
        return VK_CULL_MODE_NONE;
    }
}

VkFrontFace DirectNvnRuntime::ToVkFrontFace(FrontFace ff) {
    return ff == FrontFace::CW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

VkFilter DirectNvnRuntime::ToVkMinFilter(MinFilter f) {
    return (f == MinFilter::Linear || f == MinFilter::LinearMipmapNearest ||
            f == MinFilter::LinearMipmapLinear)
               ? VK_FILTER_LINEAR
               : VK_FILTER_NEAREST;
}

VkFilter DirectNvnRuntime::ToVkMagFilter(MagFilter f) {
    return f == MagFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

VkSamplerAddressMode DirectNvnRuntime::ToVkWrapMode(WrapMode w) {
    switch (w) {
    case WrapMode::Repeat:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case WrapMode::MirroredRepeat:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case WrapMode::ClampToBorder:
    case WrapMode::MirrorClampToBorder: // shortcut: not mirrored, Vulkan has no such mode
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case WrapMode::MirrorClamp:
    case WrapMode::MirrorClampToEdge:
        return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case WrapMode::Clamp:
    case WrapMode::ClampToEdge:
    default:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

} // namespace VideoCore::DirectNvn
