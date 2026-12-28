// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/direct_nvn/direct_nvn_runtime.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "common/alignment.h"
#include "common/cityhash.h"
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/direct_nvn/shader_translator.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/textures/astc.h"

namespace VideoCore::DirectNvn {

namespace {

constexpr u64 kGpuVaAlignment = 65536ULL;

bool GetAstcBlockDimensions(Format fmt, u32& out_bw, u32& out_bh) noexcept {
    const u32 raw = static_cast<u32>(fmt);
    u32 idx = 0;
    if (raw >= 114U && raw <= 127U) {
        idx = raw - 114U;
    } else if (raw >= 128U && raw <= 141U) {
        idx = raw - 128U;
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

template <typename T>
u32 AllocateSlot(std::vector<T>& table, u32& next_gen) {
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

    m_descriptor_pools.push_back(CreateDescriptorPoolChunk());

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
    std::scoped_lock lock{m_mutex};
    for (auto& q : m_queues) {
        if (q.alive) {
            WaitQueueTick(q, q.last_submitted_tick);
        }
    }
    m_device.GetLogical().WaitIdle();
    ReclaimDeferredResources(~u64{0});
}

vk::DescriptorPool DirectNvnRuntime::CreateDescriptorPoolChunk() {
    const std::array<VkDescriptorPoolSize, 3> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096},
    }};
    return m_device.GetLogical().CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = 4096,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    });
}

vk::DescriptorSets DirectNvnRuntime::AllocateDescriptorSet(VkDescriptorSetLayout dsl) {
    const VkDescriptorSetLayout layout = (dsl != VK_NULL_HANDLE) ? dsl : *m_descriptor_set_layout;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (m_descriptor_pools.empty()) {
            m_descriptor_pools.push_back(CreateDescriptorPoolChunk());
        }
        const VkDescriptorSetAllocateInfo alloc_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .pNext = nullptr,
            .descriptorPool = *m_descriptor_pools.back(),
            .descriptorSetCount = 1,
            .pSetLayouts = &layout,
        };
        try {
            return m_descriptor_pools.back().Allocate(alloc_info);
        } catch (const Vulkan::vk::Exception&) {
            // Pool exhausted or fragmented: chain a fresh 4096-set pool.
            m_descriptor_pools.push_back(CreateDescriptorPoolChunk());
        }
    }
    const VkDescriptorSetAllocateInfo final_info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .pNext = nullptr,
        .descriptorPool = *m_descriptor_pools.back(),
        .descriptorSetCount = 1,
        .pSetLayouts = &layout,
    };
    return m_descriptor_pools.back().Allocate(final_info);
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

void DirectNvnRuntime::RebuildProgramReflectedLayouts(ProgramEntry& prog) {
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
            .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT,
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
    auto cmd_alloc = m_command_pool.Allocate(1);
    vk::CommandBuffer cmd(cmd_alloc[0], m_device.GetDispatchLoader());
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
    const VkCommandBuffer raw_cmd = cmd_alloc[0];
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
        dev.window_origin_mode = mode;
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
        dev.depth_mode = mode;
    }
}

NvnTextureHandle DirectNvnRuntime::DeviceGetTextureHandle(u64 device_vaddr, s32 texture_id,
                                                          s32 sampler_id,
                                                          const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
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
    if (builder.device_vaddr != 0 &&
        !ReadAndVerifyHeader(builder.device_vaddr, Magic::Device, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_queues, m_next_generation);
    auto& entry = m_queues[id - 1];
    entry.last_submitted_tick = 0;
    entry.completed_tick = 0;
    return WriteHeader(queue_vaddr, Magic::Queue, id, entry.generation, mem);
}

void DirectNvnRuntime::QueueFinalize(u64 queue_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    if (!hdr || hdr->id > m_queues.size()) {
        return;
    }
    auto& q = m_queues[hdr->id - 1];
    if (q.alive && q.generation == hdr->generation) {
        WaitQueueTick(q, q.last_submitted_tick);
        q.alive = false;
        ClearHeader(queue_vaddr, mem);
    }
}

u64 DirectNvnRuntime::SafeCompletedTick() const noexcept {
    u64 safe = m_global_submitted_tick;
    for (const auto& q : m_queues) {
        if (!q.alive) {
            continue;
        }
        for (const auto& batch : q.in_flight) {
            if (batch.tick > 0) {
                safe = std::min(safe, batch.tick - 1);
            }
        }
    }
    return safe;
}

void DirectNvnRuntime::PollQueueCompletions(QueueEntry& queue) {
    auto it = queue.in_flight.begin();
    while (it != queue.in_flight.end()) {
        if (it->fence.GetStatus() == VK_SUCCESS) {
            queue.completed_tick = std::max(queue.completed_tick, it->tick);
            it = queue.in_flight.erase(it);
        } else {
            ++it;
        }
    }
    ReclaimDeferredResources(SafeCompletedTick());
}

void DirectNvnRuntime::WaitQueueTick(QueueEntry& queue, u64 target_tick) {
    if (target_tick == 0) {
        return;
    }
    auto it = queue.in_flight.begin();
    while (it != queue.in_flight.end()) {
        if (it->tick <= target_tick) {
            it->fence.Wait();
            queue.completed_tick = std::max(queue.completed_tick, it->tick);
            it = queue.in_flight.erase(it);
        } else {
            ++it;
        }
    }
    ReclaimDeferredResources(SafeCompletedTick());
}

bool DirectNvnRuntime::WaitQueueTickTimed(QueueEntry& queue, u64 target_tick, u64 timeout_ns) {
    if (target_tick == 0) {
        return true;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns);
    auto it = queue.in_flight.begin();
    while (it != queue.in_flight.end()) {
        if (it->tick <= target_tick) {
            const auto now = std::chrono::steady_clock::now();
            const u64 rem_ns = now < deadline
                                   ? static_cast<u64>(
                                         std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             deadline - now)
                                             .count())
                                   : 0ULL;
            const VkResult res = it->fence.Wait(rem_ns);
            if (res == VK_TIMEOUT) {
                return false;
            }
            queue.completed_tick = std::max(queue.completed_tick, it->tick);
            it = queue.in_flight.erase(it);
        } else {
            ++it;
        }
    }
    ReclaimDeferredResources(SafeCompletedTick());
    return true;
}

void DirectNvnRuntime::ReclaimDeferredResources(u64 completed_tick) {
    auto it = m_deferred_destruction.begin();
    while (it != m_deferred_destruction.end()) {
        if (it->retired_tick <= completed_tick) {
            it = m_deferred_destruction.erase(it);
        } else {
            ++it;
        }
    }
}

void DirectNvnRuntime::QueueFlush(u64 queue_vaddr, const GuestMemoryView& mem) {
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

void DirectNvnRuntime::QueueFinish(u64 queue_vaddr, const GuestMemoryView& mem) {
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
    const u32 id = AllocateSlot(m_syncs, m_next_generation);
    return WriteHeader(sync_vaddr, Magic::Sync, id, m_syncs[id - 1].generation, mem);
}

void DirectNvnRuntime::SyncFinalize(u64 sync_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem);
    if (!hdr || hdr->id > m_syncs.size()) {
        return;
    }
    auto& s = m_syncs[hdr->id - 1];
    if (s.alive && s.generation == hdr->generation) {
        s.alive = false;
        ClearHeader(sync_vaddr, mem);
    }
}

void DirectNvnRuntime::QueueFenceSync(u64 queue_vaddr, u64 sync_vaddr, SyncCondition, u32,
                                      GuestMemoryView& mem) {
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
    if (s.signaled && s.queue_id != 0 && s.queue_id != qhdr->id && s.queue_id <= m_queues.size()) {
        auto& other = m_queues[s.queue_id - 1];
        if (other.alive && other.generation == s.queue_generation) {
            WaitQueueTick(other, s.tick);
        }
    }
    return true;
}

SyncWaitResult DirectNvnRuntime::SyncWait(u64 sync_vaddr, u64 timeout_ns,
                                          const GuestMemoryView& mem) {
    const auto shdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem);
    if (!shdr || shdr->id > m_syncs.size()) {
        return SyncWaitResult::Failed;
    }
    const auto& s = m_syncs[shdr->id - 1];
    if (!s.alive || s.generation != shdr->generation || !s.signaled) {
        return SyncWaitResult::Failed;
    }
    if (s.queue_id == 0 || s.queue_id > m_queues.size() || s.tick == 0) {
        return SyncWaitResult::AlreadySignaled;
    }
    auto& q = m_queues[s.queue_id - 1];
    if (!q.alive || q.generation != s.queue_generation) {
        return SyncWaitResult::AlreadySignaled;
    }
    PollQueueCompletions(q);
    if (q.completed_tick >= s.tick) {
        return SyncWaitResult::AlreadySignaled;
    }
    if (timeout_ns == 0) {
        return SyncWaitResult::TimeoutExpired;
    }
    if (timeout_ns == NVN_WAIT_TIMEOUT_MAXIMUM) {
        WaitQueueTick(q, s.tick);
        return SyncWaitResult::ConditionSatisfied;
    }
    return WaitQueueTickTimed(q, s.tick, timeout_ns) ? SyncWaitResult::ConditionSatisfied
                                                     : SyncWaitResult::TimeoutExpired;
}

// --- Memory Pools & Buffers ---

bool DirectNvnRuntime::MemoryPoolInitialize(u64 pool_vaddr, const MemoryPoolBuilderPod& builder,
                                            GuestMemoryView& mem) {
    constexpr u64 kMaxPoolSize = 1ULL << 36; // 64 GiB upper cap prevents AlignUp u64 wrap
    if (builder.size == 0 || builder.size > kMaxPoolSize) {
        return false;
    }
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

        const bool cpu_accessible = !HasFlag(builder.flags, MemoryPoolFlags::CpuNoAccess);
        const Vulkan::MemoryUsage usage =
            cpu_accessible ? Vulkan::MemoryUsage::Upload : Vulkan::MemoryUsage::DeviceLocal;
        pool.host_visible = cpu_accessible;

        pool.vk_buffer = m_memory_allocator.CreateBuffer(
            {
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .size = builder.size,
                .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .queueFamilyIndexCount = 0,
                .pQueueFamilyIndices = nullptr,
            },
            usage);

        // Initial upload of guest memory if CPU-accessible storage was supplied.
        if (cpu_accessible && builder.storage_vaddr != 0) {
            auto mapped = pool.vk_buffer.Mapped();
            if (mapped.size() >= builder.size) {
                mem.ReadBytes(builder.storage_vaddr, mapped.data(), builder.size);
                pool.vk_buffer.Flush();
            }
        }

        m_pool_intervals.emplace(pool.gpu_base, id);
    }

    return WriteHeader(pool_vaddr, Magic::MemoryPool, id, pool.generation, mem);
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
    if (pool.gpu_base != 0) {
        m_pool_intervals.erase(pool.gpu_base);
    }
    if (pool.vk_buffer) {
        DeferredResource def{};
        def.retired_tick = m_global_submitted_tick;
        def.buffer = std::move(pool.vk_buffer);
        m_deferred_destruction.push_back(std::move(def));
    }
    pool.alive = false;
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

void DirectNvnRuntime::MemoryPoolFlushMappedRange(u64 pool_vaddr, s64 offset, u64 size,
                                                  const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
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
    if (pool.vk_buffer && pool.host_visible && pool.guest_vaddr != 0 &&
        uoffset <= (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
        auto mapped = pool.vk_buffer.Mapped();
        if (uoffset <= mapped.size() && size <= mapped.size() - uoffset) {
            mem.ReadBytes(pool.guest_vaddr + uoffset, mapped.data() + uoffset, size);
            pool.vk_buffer.Flush();
        }
    }
}

void DirectNvnRuntime::MemoryPoolInvalidateMappedRange(u64 pool_vaddr, s64 offset, u64 size,
                                                       GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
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
    if (pool.vk_buffer && pool.host_visible && pool.guest_vaddr != 0 &&
        uoffset <= (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
        pool.vk_buffer.Invalidate();
        auto mapped = pool.vk_buffer.Mapped();
        if (uoffset <= mapped.size() && size <= mapped.size() - uoffset) {
            mem.WriteBytes(pool.guest_vaddr + uoffset, mapped.data() + uoffset, size);
        }
    }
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
    if (!pool.alive || !pool.vk_buffer || address < pool.gpu_base) {
        return std::nullopt;
    }
    const u64 offset = address - pool.gpu_base;
    if (offset > pool.size || access_size > pool.size - offset) {
        return std::nullopt;
    }
    return ResolvedBuffer{
        .pool_id = pool_id,
        .vk_buffer = *pool.vk_buffer,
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
    const u32 id = AllocateSlot(m_buffers, m_next_generation);
    auto& buf = m_buffers[id - 1];
    buf.pool_id = phdr->id;
    buf.pool_generation = pool.generation;
    buf.pool_vaddr = builder.pool_vaddr;
    buf.offset = builder.offset;
    buf.size = builder.size;
    buf.gpu_addr = pool.gpu_base != 0 ? (pool.gpu_base + builder.offset) : 0;
    return WriteHeader(buffer_vaddr, Magic::Buffer, id, buf.generation, mem);
}

void DirectNvnRuntime::BufferFinalize(u64 buffer_vaddr, GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return;
    }
    auto& buf = m_buffers[hdr->id - 1];
    if (buf.alive && buf.generation == hdr->generation) {
        buf.alive = false;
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
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    return (buf.alive && buf.generation == hdr->generation) ? buf.pool_vaddr : 0;
}

s64 DirectNvnRuntime::BufferGetMemoryOffset(u64 buffer_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(buffer_vaddr, Magic::Buffer, mem);
    if (!hdr || hdr->id > m_buffers.size()) {
        return 0;
    }
    const auto& buf = m_buffers[hdr->id - 1];
    return (buf.alive && buf.generation == hdr->generation) ? static_cast<s64>(buf.offset) : 0;
}

void DirectNvnRuntime::BufferFlushMappedRange(u64 buffer_vaddr, s64 offset, u64 size,
                                              const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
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
    if (pool.vk_buffer && pool.host_visible && pool.guest_vaddr != 0 &&
        uoffset <= (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
        auto mapped = pool.vk_buffer.Mapped();
        if (uoffset <= mapped.size() && size <= mapped.size() - uoffset) {
            mem.ReadBytes(pool.guest_vaddr + uoffset, mapped.data() + uoffset, size);
            pool.vk_buffer.Flush();
        }
    }
}

// --- Textures, Samplers & Windows ---

u64 DirectNvnRuntime::TextureBuilderGetStorageSize(const TextureBuilderPod& builder) const {
    const u64 bpp = BytesPerPixel(static_cast<Format>(builder.format));
    return Common::AlignUp(static_cast<u64>(builder.width) * builder.height * bpp, 512ULL);
}

u64 DirectNvnRuntime::TextureBuilderGetStorageAlignment(const TextureBuilderPod&) const {
    return 512ULL;
}

bool DirectNvnRuntime::TextureInitialize(u64 texture_vaddr, const TextureBuilderPod& builder,
                                         GuestMemoryView& mem) {
    const Format fmt = static_cast<Format>(builder.format);
    const VkFormat vk_fmt = ToVkFormat(fmt);
    constexpr u32 kMaxTextureDim = 16384U;
    if (vk_fmt == VK_FORMAT_UNDEFINED || builder.width == 0 || builder.height == 0 ||
        builder.width > kMaxTextureDim || builder.height > kMaxTextureDim) {
        LOG_ERROR(Render_Vulkan, "DirectNVN: unsupported texture format={} {}x{}", builder.format,
                  builder.width, builder.height);
        return false;
    }

    u32 pool_id = 0;
    if (builder.pool_vaddr != 0) {
        if (auto phdr = ReadAndVerifyHeader(builder.pool_vaddr, Magic::MemoryPool, mem)) {
            pool_id = phdr->id;
        }
    }

    const bool is_depth = IsDepthFormat(fmt);
    const bool is_compressed = (static_cast<u32>(fmt) >= static_cast<u32>(Format::RGB_DXT1) &&
                                static_cast<u32>(fmt) <= static_cast<u32>(Format::BPTC_SFLOAT));
    const VkImageUsageFlags usage =
        is_depth
            ? (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
            : (is_compressed
                   ? (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      VK_IMAGE_USAGE_TRANSFER_DST_BIT)
                   : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));

    const VkImageAspectFlags aspect =
        is_depth ? (fmt == Format::Depth24Stencil8 || fmt == Format::Depth32FStencil8
                        ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                        : VK_IMAGE_ASPECT_DEPTH_BIT)
                 : VK_IMAGE_ASPECT_COLOR_BIT;

    vk::Image img = m_memory_allocator.CreateImage({
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = vk_fmt,
        .extent = {builder.width, builder.height, 1},
        .mipLevels = std::max(1U, builder.levels),
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });

    vk::ImageView view = m_device.GetLogical().CreateImageView({
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = vk_fmt,
        .components = {},
        .subresourceRange =
            {
                .aspectMask = is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = std::max(1U, builder.levels),
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    });

    const u32 id = AllocateSlot(m_textures, m_next_generation);
    auto& tex = m_textures[id - 1];
    tex.pool_id = pool_id;
    tex.pool_vaddr = builder.pool_vaddr;
    tex.pool_offset = builder.pool_offset;
    tex.target = static_cast<TextureTarget>(builder.target);
    tex.format = fmt;
    tex.flags = builder.flags;
    tex.vk_format = vk_fmt;
    tex.aspect = aspect;
    tex.width = builder.width;
    tex.height = builder.height;
    tex.depth = std::max(1U, builder.depth);
    tex.levels = std::max(1U, builder.levels);
    tex.samples = builder.samples;
    tex.storage_size = TextureBuilderGetStorageSize(builder);
    tex.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    tex.image = std::move(img);
    tex.image_view = std::move(view);

    return WriteHeader(texture_vaddr, Magic::Texture, id, tex.generation, mem);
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
    DeferredResource def{};
    def.retired_tick = m_global_submitted_tick;
    def.image_view = std::move(tex.image_view);
    def.image = std::move(tex.image);
    m_deferred_destruction.push_back(std::move(def));
    tex.alive = false;
    ClearHeader(texture_vaddr, mem);
}

u64 DirectNvnRuntime::TextureGetMemoryPool(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? tex.pool_vaddr : 0;
}

s64 DirectNvnRuntime::TextureGetMemoryOffset(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<s64>(tex.pool_offset) : 0;
}

u32 DirectNvnRuntime::TextureGetTarget(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<u32>(tex.target) : 0;
}

u32 DirectNvnRuntime::TextureGetFlags(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? tex.flags : 0;
}

u32 DirectNvnRuntime::TextureGetFormat(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<u32>(tex.format) : 0;
}

s32 DirectNvnRuntime::TextureGetLevels(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 1;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<s32>(tex.levels) : 1;
}

s32 DirectNvnRuntime::TextureGetSamples(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(texture_vaddr, Magic::Texture, mem);
    if (!hdr || hdr->id > m_textures.size()) {
        return 0;
    }
    const auto& tex = m_textures[hdr->id - 1];
    return (tex.alive && tex.generation == hdr->generation) ? static_cast<s32>(tex.samples) : 0;
}

u64 DirectNvnRuntime::TextureGetStorageSize(u64 texture_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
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
    const u32 mip = (view != nullptr && (view->flags & 1U) != 0) ? view->min_level : 0U;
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
    u64 byte_size = 0;
    u32 astc_bw = 0;
    u32 astc_bh = 0;
    const bool is_astc = GetAstcBlockDimensions(tex.format, astc_bw, astc_bh);
    const u32 fmt_u32 = static_cast<u32>(tex.format);
    if (is_astc) {
        byte_size = static_cast<u64>(rw) * static_cast<u64>(rh) * 4ULL;
    } else if (fmt_u32 >= static_cast<u32>(Format::RGB_DXT1) &&
               fmt_u32 <= static_cast<u32>(Format::BPTC_SFLOAT)) {
        const u64 blocks_x = (static_cast<u64>(rw) + 3ULL) / 4ULL;
        const u64 blocks_y = (static_cast<u64>(rh) + 3ULL) / 4ULL;
        const bool is_8b_block =
            (tex.format == Format::RGB_DXT1 || tex.format == Format::RGBA_DXT1 ||
             tex.format == Format::RGB_DXT1_SRGB || tex.format == Format::RGBA_DXT1_SRGB ||
             tex.format == Format::RGTC1_UNORM || tex.format == Format::RGTC1_SNORM);
        byte_size = blocks_x * blocks_y * (is_8b_block ? 8ULL : 16ULL);
    } else {
        const u64 bpp = BytesPerPixel(tex.format);
        byte_size = static_cast<u64>(rw) * static_cast<u64>(rh) * bpp;
    }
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
        const u64 bx = (static_cast<u64>(rw) + astc_bw - 1ULL) / astc_bw;
        const u64 by = (static_cast<u64>(rh) + astc_bh - 1ULL) / astc_bh;
        const u64 astc_bytes = bx * by * 16ULL;
        if (astc_bytes == 0 || astc_bytes > 64ULL * 1024ULL * 1024ULL) {
            return;
        }
        std::vector<u8> astc_src(static_cast<std::size_t>(astc_bytes));
        if (!mem.ReadBytes(data_vaddr, astc_src.data(), astc_src.size())) {
            return;
        }
        Tegra::Texture::ASTC::Decompress(
            astc_src, rw, rh, 1, astc_bw, astc_bh,
            std::span<u8>(reinterpret_cast<u8*>(mapped.data()),
                          static_cast<std::size_t>(byte_size)));
    } else if (!mem.ReadBytes(data_vaddr, mapped.data(), byte_size)) {
        return;
    }
    staging.Flush();

    auto cmd_alloc = m_command_pool.Allocate(1);
    vk::CommandBuffer cmd(cmd_alloc[0], m_device.GetDispatchLoader());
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
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .imageOffset = {region.xoffset, region.yoffset, 0},
        .imageExtent = {rw, rh, 1},
    };
    cmd.CopyBufferToImage(*staging, *tex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
    TransitionTextureLayout(cmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    cmd.End();

    auto fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc[0];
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
    vk::Sampler sampler = m_device.GetLogical().CreateSampler({
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .magFilter = ToVkMagFilter(static_cast<MagFilter>(builder.mag_filter)),
        .minFilter = ToVkMinFilter(static_cast<MinFilter>(builder.min_filter)),
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = ToVkWrapMode(static_cast<WrapMode>(builder.wrap_s)),
        .addressModeV = ToVkWrapMode(static_cast<WrapMode>(builder.wrap_t)),
        .addressModeW = ToVkWrapMode(static_cast<WrapMode>(builder.wrap_r)),
        .mipLodBias = builder.lod_bias,
        .anisotropyEnable = enable_aniso ? VK_TRUE : VK_FALSE,
        .maxAnisotropy = std::clamp(builder.max_anisotropy, 1.0f, 16.0f),
        .compareEnable = builder.compare_mode != 0 ? VK_TRUE : VK_FALSE,
        .compareOp = ToVkCompareOp(static_cast<CompareFunc>(builder.compare_func)),
        .minLod = 0.0f,
        .maxLod = 16.0f,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    });
    const u32 id = AllocateSlot(m_samplers, m_next_generation);
    m_samplers[id - 1].params = builder;
    m_samplers[id - 1].sampler = std::move(sampler);
    return WriteHeader(sampler_vaddr, Magic::Sampler, id, m_samplers[id - 1].generation, mem);
}

std::optional<SamplerBuilderPod> DirectNvnRuntime::SamplerGetParams(
    u64 sampler_vaddr, const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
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
    std::scoped_lock lock{m_mutex};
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
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return 0;
    }
    const auto& cb = m_cmd_buffers[hdr->id - 1];
    if (!cb.alive || cb.generation != hdr->generation) {
        return 0;
    }
    const u64 est = static_cast<u64>(cb.current_tokens.size()) * 32ULL;
    return cb.command_mem_size > 0 ? (std::min)(est, cb.command_mem_size) : est;
}

u64 DirectNvnRuntime::CommandBufferGetControlMemoryUsed(u64 cmd_vaddr,
                                                        const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return 0;
    }
    const auto& cb = m_cmd_buffers[hdr->id - 1];
    if (!cb.alive || cb.generation != hdr->generation) {
        return 0;
    }
    const u64 est = static_cast<u64>(cb.current_tokens.size()) * 16ULL;
    return cb.control_mem_size > 0 ? (std::min)(est, cb.control_mem_size) : est;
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
    DeferredResource def{};
    def.retired_tick = m_global_submitted_tick;
    def.sampler = std::move(s.sampler);
    m_deferred_destruction.push_back(std::move(def));
    s.alive = false;
    ClearHeader(sampler_vaddr, mem);
}

bool DirectNvnRuntime::TexturePoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64,
                                             s32 num_descriptors, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    if (num_descriptors <= 0 || num_descriptors > 65536) {
        return false;
    }
    if (mem_pool_vaddr != 0 && !ReadAndVerifyHeader(mem_pool_vaddr, Magic::MemoryPool, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_texture_pools, m_next_generation);
    auto& tp = m_texture_pools[id - 1];
    tp.slots.assign(static_cast<std::size_t>(num_descriptors), 0);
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
                                                  const GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::TexturePool, mem);
    if (!hdr || hdr->id > m_texture_pools.size() || slot_id < 0) {
        return;
    }
    auto& tp = m_texture_pools[hdr->id - 1];
    if (!tp.alive || tp.generation != hdr->generation ||
        static_cast<std::size_t>(slot_id) >= tp.slots.size()) {
        return;
    }
    if (auto tid = ResolveTextureId(texture_vaddr, mem)) {
        tp.slots[static_cast<std::size_t>(slot_id)] = *tid;
    }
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
    win.slot_last_present_tick.assign(win.texture_ids.size(), 0);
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

s32 DirectNvnRuntime::WindowGetPresentInterval(u64 window_vaddr,
                                               const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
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
    const u32 slot = win.next_acquire_slot % static_cast<u32>(win.texture_ids.size());
    win.next_acquire_slot = (slot + 1) % static_cast<u32>(win.texture_ids.size());
    out_index = static_cast<s32>(slot);

    if (sync_vaddr != 0) {
        if (auto shdr = ReadAndVerifyHeader(sync_vaddr, Magic::Sync, mem)) {
            if (shdr->id <= m_syncs.size() && m_syncs[shdr->id - 1].alive) {
                auto& s = m_syncs[shdr->id - 1];
                s.tick = win.slot_last_present_tick[slot];
                s.signaled = true;
            }
        }
    }
    return WindowAcquireTextureResult::Success;
}

void DirectNvnRuntime::QueuePresentTexture(u64 queue_vaddr, u64 window_vaddr, s32 texture_index,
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
    if (tid == 0 || tid > m_textures.size() || !m_textures[tid - 1].alive) {
        return;
    }
    auto& tex = m_textures[tid - 1];
    if (m_present_callback) {
        auto cmd_alloc = m_command_pool.Allocate(1);
        vk::CommandBuffer cmd(cmd_alloc[0], m_device.GetDispatchLoader());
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
        const VkCommandBuffer raw_cmd = cmd_alloc[0];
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

        m_present_callback(*tex.image, *tex.image_view, tex.vk_format, tex.width, tex.height);

        const u64 present_tick = ++m_global_submitted_tick;
        q.last_submitted_tick = present_tick;
        PollQueueCompletions(q);
        if (q.in_flight.empty()) {
            q.completed_tick = std::max(q.completed_tick, present_tick);
        }
        win.slot_last_present_tick[static_cast<std::size_t>(texture_index)] = present_tick;
        m_stats.direct_presents++;
        if (m_stats.direct_presents == 1 || m_stats.direct_presents == 10 ||
            (m_stats.direct_presents % 60) == 0) {
            LOG_INFO(Render_Vulkan,
                     "DirectNVN: presented live frame #{} ({}x{}, submits={}, draws={}, "
                     "pipelines={})",
                     m_stats.direct_presents, tex.width, tex.height, m_stats.direct_submits,
                     m_stats.direct_draws, m_stats.pipelines_created);
        }
        if (m_stats.direct_presents == 120 || m_stats.direct_presents == 240 ||
            m_stats.direct_presents == 360 || m_stats.direct_presents == 480) {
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
                    auto dcmd_alloc = m_command_pool.Allocate(1);
                    vk::CommandBuffer dcmd(dcmd_alloc[0], m_device.GetDispatchLoader());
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
                    dcmd.CopyImageToBuffer(*tex.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *rb,
                                           region);
                    TransitionTextureLayout(dcmd, tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    dcmd.End();
                    auto dfence = m_device.GetLogical().CreateFence({
                        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                        .pNext = nullptr,
                        .flags = 0,
                    });
                    const VkCommandBuffer raw_dcmd = dcmd_alloc[0];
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

    auto cmd_alloc = m_command_pool.Allocate(1);
    vk::CommandBuffer cmd(cmd_alloc[0], m_device.GetDispatchLoader());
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
    cmd.CopyImageToBuffer(*tex.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *readback, region);
    cmd.End();

    auto fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc[0];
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

    const u64 present_tick = ++m_global_submitted_tick;
    q.last_submitted_tick = present_tick;
    PollQueueCompletions(q);
    if (q.in_flight.empty()) {
        q.completed_tick = std::max(q.completed_tick, present_tick);
    }
    win.slot_last_present_tick[static_cast<std::size_t>(texture_index)] = present_tick;
    m_stats.direct_presents++;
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
    if (device_vaddr != 0 && !ReadAndVerifyHeader(device_vaddr, Magic::Device, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_programs, m_next_generation);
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
    for (auto* mod : {&prog.vs_module, &prog.fs_module, &prog.cs_module}) {
        if (*mod) {
            DeferredResource def{};
            def.retired_tick = m_global_submitted_tick;
            def.shader = std::move(*mod);
            m_deferred_destruction.push_back(std::move(def));
        }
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

    vk::ShaderModule staged_vs;
    vk::ShaderModule staged_fs;
    vk::ShaderModule staged_cs;
    u64 staged_vs_hash = 0;
    u64 staged_fs_hash = 0;
    u64 staged_cs_hash = 0;
    Shader::Backend::Bindings shared_bindings{};
    std::vector<ReflectedBinding> combined_reflected;
    for (s32 i = 0; i < count; ++i) {
        const auto& sd = stages[static_cast<std::size_t>(i)];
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
            const auto resolved = ResolveGpuAddress(sd.data, kUCodeDataSphOffset + kSphSize);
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
            if (sph_type == 1U || sph_type == 2U) {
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
            shdr.stage = static_cast<u32>(glslc_stage);
            // Keep the 0x30-byte UCodeData prefix intact so Maxwell's 32-byte scheduling packet
            // alignment (start_address = 0x30 + 0x50 = 0x80, 0x80 % 32 == 0) matches GPU VA!
            const u64 slice_bytes = (std::min)(resolved->remaining_size, kMaxGlslcSliceBytes);
            std::vector<u8> raw_bin(static_cast<std::size_t>(slice_bytes));
            if (!mem.ReadBytes(data_cpu_base, raw_bin.data(), raw_bin.size())) {
                return false;
            }
            auto translated =
                Settings::CurrentProgramIsSwitch2()
                    ? TranslateSwitch2GlslcAmpereToSpirv(
                          glslc_stage,
                          std::span<const u8>(raw_bin).subspan(
                              static_cast<std::size_t>(payload_off)),
                          m_device, {1, 1, 1}, 0, &shared_bindings)
                    : TranslateMaxwellBinaryToSpirv(glslc_stage, raw_bin, m_device, {1, 1, 1}, 0,
                                                    static_cast<u32>(payload_off),
                                                    &shared_bindings);
            if (!translated.ok) {
                LOG_WARNING(Render_Vulkan,
                            "DirectNVN: GLSLC {} translation failed (stage={}, data={:#x}): {}",
                            Settings::CurrentProgramIsSwitch2() ? "Switch2-Ampere" : "Maxwell",
                            static_cast<u32>(glslc_stage), sd.data, translated.error);
                RecordUnsupportedCall("nvnProgramSetShaders(glslc-translate-fail)");
                return false;
            }
            words = std::move(translated.spirv);
            for (const auto& rb : translated.reflected_bindings) {
                combined_reflected.push_back(rb);
            }
            LOG_INFO(Render_Vulkan,
                     "DirectNVN: compiled real Switch GLSLC shader (stage={}, spirv_words={}, "
                     "bindings={})",
                     static_cast<u32>(glslc_stage), words.size(),
                     translated.reflected_bindings.size());
        } else {
            LOG_WARNING(Render_Vulkan, "DirectNVN: unsupported shader control magic={:#x}",
                        shdr.magic);
            RecordUnsupportedCall("nvnProgramSetShaders(unknown-magic)");
            return false;
        }
        vk::ShaderModule mod = Vulkan::BuildShader(m_device, words);
        if (!mod) {
            return false;
        }
        const u64 hash = Common::CityHash64(reinterpret_cast<const char*>(words.data()),
                                            words.size() * sizeof(u32));
        switch (static_cast<ShaderStage>(shdr.stage)) {
        case ShaderStage::Vertex:
            staged_vs = std::move(mod);
            staged_vs_hash = hash;
            break;
        case ShaderStage::Fragment:
            staged_fs = std::move(mod);
            staged_fs_hash = hash;
            break;
        case ShaderStage::Compute:
            staged_cs = std::move(mod);
            staged_cs_hash = hash;
            break;
        default:
            RecordUnsupportedCall("nvnProgramSetShaders(stage)");
            return false;
        }
    }
    auto retire_old = [&](vk::ShaderModule& slot) {
        if (slot) {
            DeferredResource def{};
            def.retired_tick = m_global_submitted_tick;
            def.shader = std::move(slot);
            m_deferred_destruction.push_back(std::move(def));
        }
    };
    if (staged_vs) {
        retire_old(prog.vs_module);
        prog.vs_module = std::move(staged_vs);
        prog.vs_hash = staged_vs_hash;
    }
    if (staged_fs) {
        retire_old(prog.fs_module);
        prog.fs_module = std::move(staged_fs);
        prog.fs_hash = staged_fs_hash;
    }
    if (staged_cs) {
        retire_old(prog.cs_module);
        prog.cs_module = std::move(staged_cs);
        prog.cs_hash = staged_cs_hash;
    }
    prog.reflected_bindings = std::move(combined_reflected);
    RebuildProgramReflectedLayouts(prog);
    return true;
}

// --- Command Buffers ---

bool DirectNvnRuntime::CommandBufferInitialize(u64 cmd_vaddr, u64 device_vaddr,
                                               GuestMemoryView& mem) {
    if (device_vaddr != 0 && !ReadAndVerifyHeader(device_vaddr, Magic::Device, mem)) {
        return false;
    }
    const u32 id = AllocateSlot(m_cmd_buffers, m_next_generation);
    return WriteHeader(cmd_vaddr, Magic::CommandBuffer, id, m_cmd_buffers[id - 1].generation, mem);
}

void DirectNvnRuntime::CommandBufferFinalize(u64 cmd_vaddr, GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    if (cb.alive && cb.generation == hdr->generation) {
        for (const NvnCommandHandle h : cb.owned_handles) {
            m_recorded_lists.erase(h);
        }
        cb.owned_handles.clear();
        cb.current_tokens.clear();
        cb.alive = false;
        ClearHeader(cmd_vaddr, mem);
    }
}

void DirectNvnRuntime::CommandBufferAddCommandMemory(u64 cmd_vaddr, u64, s64, u64 size,
                                                     const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    if (cb.alive && cb.generation == hdr->generation) {
        cb.command_mem_size += size;
    }
}

void DirectNvnRuntime::CommandBufferAddControlMemory(u64 cmd_vaddr, u64, u64 size,
                                                     const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    if (cb.alive && cb.generation == hdr->generation) {
        cb.control_mem_size += size;
    }
}

bool DirectNvnRuntime::CommandBufferIsRecording(u64 cmd_vaddr,
                                                const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return false;
    }
    const auto& cb = m_cmd_buffers[hdr->id - 1];
    return cb.alive && cb.generation == hdr->generation && cb.recording;
}

void DirectNvnRuntime::CommandBufferBeginRecording(u64 cmd_vaddr, const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    if (!cb.alive || cb.generation != hdr->generation) {
        return;
    }
    cb.current_tokens.clear();
    cb.recording = true;
}

NvnCommandHandle DirectNvnRuntime::CommandBufferEndRecording(u64 cmd_vaddr,
                                                             const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return 0;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    if (!cb.alive || cb.generation != hdr->generation || !cb.recording) {
        return 0;
    }
    cb.recording = false;
    const NvnCommandHandle handle = m_next_command_handle++;
    m_recorded_lists.emplace(handle, RecordedCommandList{std::move(cb.current_tokens)});
    cb.owned_handles.push_back(handle);
    cb.current_tokens.clear();
    return handle;
}

void DirectNvnRuntime::CommandBufferPushToken(u64 cmd_vaddr, CommandToken token,
                                              const GuestMemoryView& mem) {
    const auto hdr = ReadAndVerifyHeader(cmd_vaddr, Magic::CommandBuffer, mem);
    if (!hdr || hdr->id > m_cmd_buffers.size()) {
        return;
    }
    auto& cb = m_cmd_buffers[hdr->id - 1];
    if (!cb.alive || cb.generation != hdr->generation || !cb.recording) {
        return;
    }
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
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(sampler_vaddr, Magic::Sampler, mem);
    if (!hdr || hdr->id > m_samplers.size() || !m_samplers[hdr->id - 1].alive ||
        m_samplers[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

std::optional<u32> DirectNvnRuntime::ResolveTexturePoolId(u64 pool_vaddr,
                                                          const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
    const auto hdr = ReadAndVerifyHeader(pool_vaddr, Magic::TexturePool, mem);
    if (!hdr || hdr->id > m_texture_pools.size() || !m_texture_pools[hdr->id - 1].alive ||
        m_texture_pools[hdr->id - 1].generation != hdr->generation) {
        return std::nullopt;
    }
    return hdr->id;
}

std::optional<u32> DirectNvnRuntime::ResolveSamplerPoolId(u64 pool_vaddr,
                                                          const GuestMemoryView& mem) const {
    std::scoped_lock lock{m_mutex};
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
    m_stats.unsupported_calls++;
    LOG_WARNING(Render_Vulkan, "DirectNVN: unsupported call '{}'", name);
}

// --- Vulkan Replay Helpers ---

void DirectNvnRuntime::TransitionTextureLayout(vk::CommandBuffer cmdbuf, TextureEntry& tex,
                                               VkImageLayout new_layout) {
    if (tex.current_layout == new_layout) {
        return;
    }
    VkAccessFlags src_access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkAccessFlags dst_access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    VkPipelineStageFlags src_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkPipelineStageFlags dst_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    if (tex.current_layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        src_access = 0;
        src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    }

    const VkImageMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = tex.current_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = *tex.image,
        .subresourceRange =
            {
                .aspectMask = tex.aspect,
                .baseMipLevel = 0,
                .levelCount = tex.levels,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };
    cmdbuf.PipelineBarrier(src_stage, dst_stage, 0, barrier);
    tex.current_layout = new_layout;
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

    const u32 num_colors = std::min(key.num_colors, kMaxMrtAttachments);
    for (u32 i = 0; i < num_colors; ++i) {
        if (key.color_formats[i] == VK_FORMAT_UNDEFINED) {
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
    for (const auto& [k, pipe] : m_pipelines) {
        if (k == key) {
            m_stats.pipeline_cache_hits++;
            return *pipe;
        }
    }

    const std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = *prog.vs_module,
            .pName = "main",
            .pSpecializationInfo = nullptr,
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = *prog.fs_module,
            .pName = "main",
            .pSpecializationInfo = nullptr,
        },
    }};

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
        .primitiveRestartEnable = VK_FALSE,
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
    const u32 num_color_atts = std::min(key.num_colors, kMaxMrtAttachments);
    for (u32 i = 0; i < num_color_atts; ++i) {
        const bool blend_on = ((key.color.blend_enable_mask >> i) & 1U) != 0;
        const u32 cm = (key.channel_mask.mask >> (i * 4U)) & 0xFU;
        const VkColorComponentFlags write_mask =
            ((cm & 1U) ? VK_COLOR_COMPONENT_R_BIT : 0U) |
            ((cm & 2U) ? VK_COLOR_COMPONENT_G_BIT : 0U) |
            ((cm & 4U) ? VK_COLOR_COMPONENT_B_BIT : 0U) |
            ((cm & 8U) ? VK_COLOR_COMPONENT_A_BIT : 0U);
        blend_atts[i] = {
            .blendEnable = blend_on ? VK_TRUE : VK_FALSE,
            .srcColorBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(key.blend.src_color)),
            .dstColorBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(key.blend.dst_color)),
            .colorBlendOp = ToVkBlendOp(static_cast<BlendEquation>(key.blend.color_eq)),
            .srcAlphaBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(key.blend.src_alpha)),
            .dstAlphaBlendFactor = ToVkBlendFactor(static_cast<BlendFunc>(key.blend.dst_alpha)),
            .alphaBlendOp = ToVkBlendOp(static_cast<BlendEquation>(key.blend.alpha_eq)),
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

    const std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT,
                                                   VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamic_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .dynamicStateCount = static_cast<u32>(dyn_states.size()),
        .pDynamicStates = dyn_states.data(),
    };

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

    const VkPipeline raw = *pipe;
    m_pipelines.emplace_back(key, std::move(pipe));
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
                    .module = *prog.cs_module,
                    .pName = "main",
                    .pSpecializationInfo = nullptr,
                },
            .layout = layout,
            .basePipelineHandle = VK_NULL_HANDLE,
            .basePipelineIndex = -1,
        },
        *m_pipeline_cache);
    const VkPipeline raw = *pipe;
    m_compute_pipelines.emplace_back(prog.cs_hash, std::move(pipe));
    m_stats.pipelines_created++;
    return raw;
}

// --- Direct Vulkan Replay (`nvnQueueSubmitCommands`) ---

void DirectNvnRuntime::QueueSubmitCommands(u64 queue_vaddr, s32 num_commands,
                                           std::span<const NvnCommandHandle> handles,
                                           GuestMemoryView& mem) {
    std::scoped_lock lock{m_mutex};
    const auto qhdr = ReadAndVerifyHeader(queue_vaddr, Magic::Queue, mem);
    if (!qhdr || qhdr->id > m_queues.size() || num_commands <= 0) {
        return;
    }
    auto& queue = m_queues[qhdr->id - 1];
    if (!queue.alive || queue.generation != qhdr->generation) {
        return;
    }
    PollQueueCompletions(queue);
    const u64 submission_tick = ++m_global_submitted_tick;

    auto cmd_alloc = m_command_pool.Allocate(1);
    vk::CommandBuffer cmd(cmd_alloc[0], m_device.GetDispatchLoader());
    std::vector<vk::DescriptorSets> batch_descriptor_sets;
    std::vector<vk::Buffer> batch_transient_buffers;
    cmd.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });

    // Dynamic replay state for this submission
    u32 num_color_rts = 0;
    std::array<u32, kMaxMrtAttachments> color_tex_ids{};
    u32 depth_tex_id = 0;
    u32 program_id = 0;
    u32& bound_tex_pool_id = queue.bound_tex_pool_id;
    u32& bound_smp_pool_id = queue.bound_smp_pool_id;

    // Unified-memory coherency helper: on Switch, CpuUncached pools are written directly by the
    // guest CPU without explicit FlushMappedRange. Sync the referenced range before GPU reads it.
    auto sync_guest_buffer = [&](const ResolvedBuffer& res, u64 size) {
        if (size == 0 || res.pool_id == 0 || res.pool_id > m_pools.size()) {
            return;
        }
        auto& pool = m_pools[res.pool_id - 1];
        if (!pool.alive || !pool.host_visible || !pool.vk_buffer || pool.guest_vaddr == 0) {
            return;
        }
        if (res.offset > pool.size || size > pool.size - res.offset ||
            res.offset > (std::numeric_limits<u64>::max)() - pool.guest_vaddr) {
            return;
        }
        auto mapped = pool.vk_buffer.Mapped();
        if (res.offset <= mapped.size() && size <= mapped.size() - res.offset) {
            mem.ReadBytes(pool.guest_vaddr + res.offset, mapped.data() + res.offset, size);
            pool.vk_buffer.Flush();
        }
    };
    VkViewport viewport{0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {64, 64}};
    CmdBindVertexAttribState vertex_attribs{};
    CmdBindVertexStreamState vertex_streams{};
    constexpr std::size_t kNumStages = 6;
    constexpr std::size_t kMaxSlots = 16;
    constexpr std::size_t kMaxTexSlots = 32;
    std::array<std::pair<NvnBufferAddress, u64>, kMaxVertexStreams> vertex_buffers{};
    std::array<std::array<std::pair<NvnBufferAddress, u64>, kMaxSlots>, kNumStages> bound_ubos{};
    std::array<std::array<std::pair<NvnBufferAddress, u64>, kMaxSlots>, kNumStages> bound_ssbos{};
    std::array<std::array<std::pair<u32, u32>, kMaxTexSlots>, kNumStages> bound_textures{};
    std::pair<NvnBufferAddress, u64> bound_ubo{0, 0};
    std::pair<NvnBufferAddress, u64> bound_ssbo{0, 0};
    std::pair<u32, u32> bound_tex_sampler{0, 0};
    BlendStatePod blend_state{};
    ColorStatePod color_state{};
    ChannelMaskStatePod channel_mask_state{};
    MultisampleStatePod multisample_state{};
    DepthStencilStatePod depth_stencil_state{};
    PolygonStatePod polygon_state{};

    bool in_render_pass = false;
    VkRenderPass active_rp = VK_NULL_HANDLE;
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
        for (u32 i = 0; i < num_color_rts; ++i) {
            const u32 cid = color_tex_ids[i];
            if (cid != 0 && cid <= m_textures.size() && m_textures[cid - 1].alive) {
                auto& ctex = m_textures[cid - 1];
                TransitionTextureLayout(cmd, ctex, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                rp_key.color_formats[rp_key.num_colors++] = ctex.vk_format;
                rp_key.load_color = true;
                views.push_back(*ctex.image_view);
                if (fb_width == 0) {
                    fb_width = ctex.width;
                    fb_height = ctex.height;
                }
            }
        }
        if (depth_tex_id != 0 && depth_tex_id <= m_textures.size() &&
            m_textures[depth_tex_id - 1].alive) {
            auto& dtex = m_textures[depth_tex_id - 1];
            TransitionTextureLayout(cmd, dtex, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            rp_key.depth_format = dtex.vk_format;
            rp_key.load_depth = true;
            views.push_back(*dtex.image_view);
            if (fb_width == 0) {
                fb_width = dtex.width;
                fb_height = dtex.height;
            }
        }
        if (views.empty()) {
            return false;
        }

        active_rp = GetOrCreateRenderPass(rp_key);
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

    auto prepare_draw = [&](DrawPrimitive mode) -> bool {
        if (program_id == 0 || program_id > m_programs.size() || !m_programs[program_id - 1].alive) {
            return false;
        }
        const auto& prog = m_programs[program_id - 1];
        if (!prog.vs_module || !prog.fs_module) {
            return false;
        }
        if (!ensure_render_pass()) {
            return false;
        }

        PipelineKey pkey{};
        pkey.vs_hash = prog.vs_hash;
        pkey.fs_hash = prog.fs_hash;
        for (u32 i = 0; i < num_color_rts; ++i) {
            const u32 cid = color_tex_ids[i];
            if (cid != 0 && cid <= m_textures.size() && m_textures[cid - 1].alive) {
                pkey.color_formats[pkey.num_colors++] = m_textures[cid - 1].vk_format;
            }
        }
        pkey.depth_format = (depth_tex_id != 0 && depth_tex_id <= m_textures.size())
                                ? m_textures[depth_tex_id - 1].vk_format
                                : VK_FORMAT_UNDEFINED;
        pkey.topology = mode;
        pkey.attrib_count = vertex_attribs.count;
        pkey.attribs = vertex_attribs.attribs;
        pkey.stream_count = vertex_streams.count;
        pkey.streams = vertex_streams.streams;
        pkey.blend = blend_state;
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
                    if (auto res = ResolveGpuAddress(u.first, sizeof(f))) {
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
                                        : std::pair<u32, u32>{0, 0};
                    rb_s += fmt::format(" TEX(st={},cb={},off={:#x},slot={},tid={},sid={})", st,
                                        rb.cbuf_index, rb.cbuf_offset, rb.nvn_slot, tp.first,
                                        tp.second);
                }
            }
            std::array<f32, 6> vf{};
            if (auto res = ResolveGpuAddress(vertex_buffers[0].first, sizeof(vf))) {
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
        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        cmd.SetViewport(0, viewport);
        cmd.SetScissor(0, scissor);

        // Bind vertex buffers via interval table.
        for (u32 i = 0; i < vertex_streams.count; ++i) {
            if (vertex_buffers[i].first != 0) {
                if (auto resolved =
                        ResolveGpuAddress(vertex_buffers[i].first, vertex_buffers[i].second)) {
                    sync_guest_buffer(*resolved, vertex_buffers[i].second);
                    cmd.BindVertexBuffer(i, resolved->vk_buffer, resolved->offset);
                }
            }
        }

        // Allocate & update descriptor set via chained descriptor pools.
        vk::DescriptorSets dsets = AllocateDescriptorSet(active_dsl);
        const VkDescriptorSet dset = dsets[0];
        batch_descriptor_sets.push_back(std::move(dsets));

        if (prog.reflected_dsl && !prog.reflected_bindings.empty()) {
            std::vector<VkDescriptorBufferInfo> buf_infos(prog.reflected_bindings.size());
            std::vector<VkDescriptorImageInfo> img_infos(prog.reflected_bindings.size());
            std::vector<VkWriteDescriptorSet> writes;
            writes.reserve(prog.reflected_bindings.size());
            for (std::size_t bi = 0; bi < prog.reflected_bindings.size(); ++bi) {
                const auto& rb = prog.reflected_bindings[bi];
                const std::size_t st =
                    std::min<std::size_t>(static_cast<std::size_t>(rb.stage), kNumStages - 1);
                if (rb.kind == ReflectedBindingKind::UniformBuffer) {
                    buf_infos[bi] = {*m_dummy_ubo, 0, 256};
                    if (rb.nvn_slot < bound_ubos[st].size()) {
                        const auto ubo_pair = bound_ubos[st][rb.nvn_slot];
                        if (ubo_pair.first != 0 && ubo_pair.second > 0) {
                            if (auto res = ResolveGpuAddress(ubo_pair.first, ubo_pair.second)) {
                                sync_guest_buffer(*res, ubo_pair.second);
                                buf_infos[bi] = {res->vk_buffer, res->offset, ubo_pair.second};
                            }
                        }
                    }
                    writes.push_back({
                        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                        .pNext = nullptr,
                        .dstSet = dset,
                        .dstBinding = rb.vk_binding,
                        .dstArrayElement = 0,
                        .descriptorCount = 1,
                        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                        .pImageInfo = nullptr,
                        .pBufferInfo = &buf_infos[bi],
                        .pTexelBufferView = nullptr,
                    });
                } else if (rb.kind == ReflectedBindingKind::StorageBuffer) {
                    buf_infos[bi] = {*m_dummy_ubo, 0, 256};
                    if (rb.nvn_slot < bound_ssbos[st].size()) {
                        const auto ssbo_pair = bound_ssbos[st][rb.nvn_slot];
                        if (ssbo_pair.first != 0 && ssbo_pair.second > 0) {
                            if (auto res = ResolveGpuAddress(ssbo_pair.first, ssbo_pair.second)) {
                                buf_infos[bi] = {res->vk_buffer, res->offset, ssbo_pair.second};
                            }
                        }
                    }
                    writes.push_back({
                        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                        .pNext = nullptr,
                        .dstSet = dset,
                        .dstBinding = rb.vk_binding,
                        .dstArrayElement = 0,
                        .descriptorCount = 1,
                        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                        .pImageInfo = nullptr,
                        .pBufferInfo = &buf_infos[bi],
                        .pTexelBufferView = nullptr,
                    });
                } else {
                    img_infos[bi] = {*m_dummy_sampler, *m_dummy_image_view,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    if (rb.nvn_slot < bound_textures[st].size()) {
                        const auto tp = bound_textures[st][rb.nvn_slot];
                        if (tp.first != 0 && tp.first <= m_textures.size() &&
                            m_textures[tp.first - 1].alive) {
                            img_infos[bi].imageView = *m_textures[tp.first - 1].image_view;
                            if (tp.second != 0 && tp.second <= m_samplers.size() &&
                                m_samplers[tp.second - 1].alive) {
                                img_infos[bi].sampler = *m_samplers[tp.second - 1].sampler;
                            }
                        }
                    }
                    writes.push_back({
                        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                        .pNext = nullptr,
                        .dstSet = dset,
                        .dstBinding = rb.vk_binding,
                        .dstArrayElement = 0,
                        .descriptorCount = 1,
                        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                        .pImageInfo = &img_infos[bi],
                        .pBufferInfo = nullptr,
                        .pTexelBufferView = nullptr,
                    });
                }
            }
            m_device.GetLogical().UpdateDescriptorSets(writes, {});
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, active_layout, 0, dset, {});
            return true;
        }

        VkDescriptorBufferInfo ubo_info{*m_dummy_ubo, 0, 256};
        if (bound_ubo.first != 0 && bound_ubo.second > 0) {
            if (auto resolved = ResolveGpuAddress(bound_ubo.first, bound_ubo.second)) {
                ubo_info = {resolved->vk_buffer, resolved->offset, bound_ubo.second};
            }
        }

        VkDescriptorImageInfo img_info{
            *m_dummy_sampler, *m_dummy_image_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        if (bound_tex_sampler.first != 0 && bound_tex_sampler.first <= m_textures.size() &&
            m_textures[bound_tex_sampler.first - 1].alive) {
            auto& stex = m_textures[bound_tex_sampler.first - 1];
            img_info.imageView = *stex.image_view;
            img_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (bound_tex_sampler.second != 0 && bound_tex_sampler.second <= m_samplers.size() &&
                m_samplers[bound_tex_sampler.second - 1].alive) {
                img_info.sampler = *m_samplers[bound_tex_sampler.second - 1].sampler;
            }
        }

        VkDescriptorBufferInfo ssbo_info{*m_dummy_ubo, 0, 256};
        if (bound_ssbo.first != 0 && bound_ssbo.second > 0) {
            if (auto resolved = ResolveGpuAddress(bound_ssbo.first, bound_ssbo.second)) {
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

    const std::size_t count =
        std::min(static_cast<std::size_t>(num_commands), handles.size());
    for (std::size_t h_idx = 0; h_idx < count; ++h_idx) {
        const auto it = m_recorded_lists.find(handles[h_idx]);
        if (it == m_recorded_lists.end()) {
            continue;
        }
        for (const auto& token : it->second.tokens) {
            std::visit(
                [&](const auto& t) {
                    using T = std::decay_t<decltype(t)>;
                    if constexpr (std::is_same_v<T, CmdSetRenderTargets>) {
                        end_render_pass();
                        num_color_rts = std::min(t.num_colors, kMaxMrtAttachments);
                        for (u32 i = 0; i < num_color_rts; ++i) {
                            color_tex_ids[i] = t.color_texture_ids[i];
                        }
                        depth_tex_id = t.depth_texture_id;
                    } else if constexpr (std::is_same_v<T, CmdSetViewport>) {
                        viewport = {static_cast<f32>(t.x), static_cast<f32>(t.y),
                                    static_cast<f32>(t.width), static_cast<f32>(t.height),
                                    0.0f, 1.0f};
                    } else if constexpr (std::is_same_v<T, CmdSetScissor>) {
                        scissor = {{t.x, t.y},
                                   {static_cast<u32>(std::max(0, t.width)),
                                    static_cast<u32>(std::max(0, t.height))}};
                    } else if constexpr (std::is_same_v<T, CmdClearColor>) {
                        if (t.index < num_color_rts && ensure_render_pass()) {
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
                        if (ensure_render_pass() && depth_tex_id != 0) {
                            VkImageAspectFlags clear_aspect = 0;
                            if (t.depth_mask) {
                                clear_aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
                            }
                            if (t.stencil_mask != 0 &&
                                (m_textures[depth_tex_id - 1].aspect &
                                 VK_IMAGE_ASPECT_STENCIL_BIT) != 0) {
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
                        }
                    } else if constexpr (std::is_same_v<T, CmdSetTexturePool>) {
                        bound_tex_pool_id = t.pool_id;
                    } else if constexpr (std::is_same_v<T, CmdSetSamplerPool>) {
                        bound_smp_pool_id = t.pool_id;
                    } else if constexpr (std::is_same_v<T, CmdBindTexture>) {
                        u32 resolved_tid = t.texture_id;
                        u32 resolved_sid = t.sampler_id;
                        if (t.use_packed_handle) {
                            const u32 tex_slot = static_cast<u32>(t.packed_handle & 0xFFFFFULL);
                            const u32 smp_slot =
                                static_cast<u32>((t.packed_handle >> 20) & 0xFFFULL);
                            if (bound_tex_pool_id != 0 &&
                                bound_tex_pool_id <= m_texture_pools.size() &&
                                m_texture_pools[bound_tex_pool_id - 1].alive &&
                                tex_slot < m_texture_pools[bound_tex_pool_id - 1].slots.size()) {
                                resolved_tid =
                                    m_texture_pools[bound_tex_pool_id - 1].slots[tex_slot];
                            }
                            if (bound_smp_pool_id != 0 &&
                                bound_smp_pool_id <= m_sampler_pools.size() &&
                                m_sampler_pools[bound_smp_pool_id - 1].alive &&
                                smp_slot < m_sampler_pools[bound_smp_pool_id - 1].slots.size()) {
                                resolved_sid =
                                    m_sampler_pools[bound_smp_pool_id - 1].slots[smp_slot];
                            }
                        }
                        bound_tex_sampler = {resolved_tid, resolved_sid};
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxTexSlots) {
                            bound_textures[st][t.index] = {resolved_tid, resolved_sid};
                        }
                        if (resolved_tid != 0 && resolved_tid <= m_textures.size() &&
                            m_textures[resolved_tid - 1].alive &&
                            m_textures[resolved_tid - 1].current_layout !=
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                            end_render_pass();
                            TransitionTextureLayout(cmd, m_textures[resolved_tid - 1],
                                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                        }
                    } else if constexpr (std::is_same_v<T, CmdBindSeparateTexture>) {
                        u32 resolved_tid = 0;
                        const u32 tex_slot = static_cast<u32>(t.handle & 0xFFFFFULL);
                        if (bound_tex_pool_id != 0 && bound_tex_pool_id <= m_texture_pools.size() &&
                            m_texture_pools[bound_tex_pool_id - 1].alive &&
                            tex_slot < m_texture_pools[bound_tex_pool_id - 1].slots.size()) {
                            resolved_tid = m_texture_pools[bound_tex_pool_id - 1].slots[tex_slot];
                        }
                        const std::size_t st = static_cast<std::size_t>(t.stage);
                        if (st < kNumStages && t.index < kMaxTexSlots) {
                            bound_textures[st][t.index].first = resolved_tid;
                        }
                        if (resolved_tid != 0 && resolved_tid <= m_textures.size() &&
                            m_textures[resolved_tid - 1].alive &&
                            m_textures[resolved_tid - 1].current_layout !=
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                            end_render_pass();
                            TransitionTextureLayout(cmd, m_textures[resolved_tid - 1],
                                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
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
                        blend_state = t.state;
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
                            if (auto res = ResolveGpuAddress(t.dst_address, t.data.size())) {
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
                                    const auto& dst_pool = m_pools[res->pool_id - 1];
                                    if (dst_pool.alive && dst_pool.guest_vaddr != 0 &&
                                        !HasFlag(dst_pool.flags, MemoryPoolFlags::CpuNoAccess) &&
                                        res->offset <= dst_pool.size &&
                                        t.data.size() <= dst_pool.size - res->offset &&
                                        res->offset <= (std::numeric_limits<u64>::max)() -
                                                           dst_pool.guest_vaddr) {
                                        mem.WriteBytes(dst_pool.guest_vaddr + res->offset,
                                                       t.data.data(), t.data.size());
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
                        if (t.count > 0 && t.first >= 0 && prepare_draw(t.mode)) {
                            cmd.Draw(static_cast<u32>(t.count), 1, static_cast<u32>(t.first), 0);
                            m_stats.direct_draws++;
                        }
                    } else if constexpr (std::is_same_v<T, CmdDrawElements>) {
                        if (t.count > 0 && prepare_draw(t.mode)) {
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
                            if (auto resolved = ResolveGpuAddress(
                                    t.index_buffer, static_cast<u64>(t.count) * elem_size)) {
                                sync_guest_buffer(*resolved,
                                                  static_cast<u64>(t.count) * elem_size);
                                cmd.BindIndexBuffer(resolved->vk_buffer, resolved->offset, vk_idx);
                                cmd.DrawIndexed(static_cast<u32>(t.count), 1, 0, t.base_vertex, 0);
                                m_stats.direct_draws++;
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdCopyBufferToTexture>) {
                        end_render_pass();
                        if (t.dst_texture_id != 0 && t.dst_texture_id <= m_textures.size() &&
                            m_textures[t.dst_texture_id - 1].alive && t.region.xoffset >= 0 &&
                            t.region.yoffset >= 0) {
                            auto& dst = m_textures[t.dst_texture_id - 1];
                            const u32 w = t.region.width > 0 ? static_cast<u32>(t.region.width)
                                                             : dst.width;
                            const u32 h = t.region.height > 0 ? static_cast<u32>(t.region.height)
                                                              : dst.height;
                            const u32 xoff = static_cast<u32>(t.region.xoffset);
                            const u32 yoff = static_cast<u32>(t.region.yoffset);
                            if (xoff <= dst.width && w <= dst.width - xoff && yoff <= dst.height &&
                                h <= dst.height - yoff) {
                                u32 astc_bw = 0;
                                u32 astc_bh = 0;
                                if (GetAstcBlockDimensions(dst.format, astc_bw, astc_bh)) {
                                    const u64 bx = (static_cast<u64>(w) + astc_bw - 1ULL) / astc_bw;
                                    const u64 by = (static_cast<u64>(h) + astc_bh - 1ULL) / astc_bh;
                                    const u64 astc_bytes = bx * by * 16ULL;
                                    const u64 rgba_bytes = static_cast<u64>(w) * h * 4ULL;
                                    if (astc_bytes > 0 && rgba_bytes <= 64ULL * 1024ULL * 1024ULL) {
                                        if (auto resolved =
                                                ResolveGpuAddress(t.src_address, astc_bytes)) {
                                            sync_guest_buffer(*resolved, astc_bytes);
                                            const auto& pool = m_pools[resolved->pool_id - 1];
                                            if (pool.alive && pool.guest_vaddr != 0 &&
                                                resolved->offset <=
                                                    (std::numeric_limits<u64>::max)() -
                                                        pool.guest_vaddr) {
                                                std::vector<u8> astc_src(
                                                    static_cast<std::size_t>(astc_bytes));
                                                if (mem.ReadBytes(pool.guest_vaddr +
                                                                      resolved->offset,
                                                                  astc_src.data(),
                                                                  astc_src.size())) {
                                                    vk::Buffer staging =
                                                        m_memory_allocator.CreateBuffer(
                                                            {
                                                                .sType =
                                                                    VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                                                .pNext = nullptr,
                                                                .flags = 0,
                                                                .size = rgba_bytes,
                                                                .usage =
                                                                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                                .sharingMode =
                                                                    VK_SHARING_MODE_EXCLUSIVE,
                                                                .queueFamilyIndexCount = 0,
                                                                .pQueueFamilyIndices = nullptr,
                                                            },
                                                            Vulkan::MemoryUsage::Upload);
                                                    auto mapped = staging.Mapped();
                                                    if (mapped.size() >= rgba_bytes) {
                                                        Tegra::Texture::ASTC::Decompress(
                                                            astc_src, w, h, 1, astc_bw, astc_bh,
                                                            std::span<u8>(
                                                                reinterpret_cast<u8*>(
                                                                    mapped.data()),
                                                                static_cast<std::size_t>(
                                                                    rgba_bytes)));
                                                        staging.Flush();
                                                        TransitionTextureLayout(
                                                            cmd, dst,
                                                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                                                        const VkBufferImageCopy region{
                                                            .bufferOffset = 0,
                                                            .bufferRowLength = 0,
                                                            .bufferImageHeight = 0,
                                                            .imageSubresource =
                                                                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0,
                                                                 1},
                                                            .imageOffset = {t.region.xoffset,
                                                                            t.region.yoffset, 0},
                                                            .imageExtent = {w, h, 1},
                                                        };
                                                        cmd.CopyBufferToImage(
                                                            *staging, *dst.image,
                                                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                            region);
                                                        TransitionTextureLayout(
                                                            cmd, dst,
                                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                                                        batch_transient_buffers.push_back(
                                                            std::move(staging));
                                                        m_stats.direct_copies++;
                                                    }
                                                }
                                            }
                                        }
                                    }
                                } else {
                                    u64 copy_bytes =
                                        static_cast<u64>(w) * h * BytesPerPixel(dst.format);
                                    const u32 f32 = static_cast<u32>(dst.format);
                                    if (f32 >= static_cast<u32>(Format::RGB_DXT1) &&
                                        f32 <= static_cast<u32>(Format::BPTC_SFLOAT)) {
                                        const u64 bx = (static_cast<u64>(w) + 3ULL) / 4ULL;
                                        const u64 by = (static_cast<u64>(h) + 3ULL) / 4ULL;
                                        const bool is_8b =
                                            (dst.format == Format::RGB_DXT1 ||
                                             dst.format == Format::RGBA_DXT1 ||
                                             dst.format == Format::RGB_DXT1_SRGB ||
                                             dst.format == Format::RGBA_DXT1_SRGB ||
                                             dst.format == Format::RGTC1_UNORM ||
                                             dst.format == Format::RGTC1_SNORM);
                                        copy_bytes = bx * by * (is_8b ? 8ULL : 16ULL);
                                    }
                                    if (auto resolved =
                                            ResolveGpuAddress(t.src_address, copy_bytes)) {
                                        sync_guest_buffer(*resolved, copy_bytes);
                                        TransitionTextureLayout(
                                            cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                                        const VkBufferImageCopy region{
                                            .bufferOffset = resolved->offset,
                                            .bufferRowLength = 0,
                                            .bufferImageHeight = 0,
                                            .imageSubresource =
                                                {
                                                    .aspectMask = IsDepthFormat(dst.format)
                                                                      ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                      : VK_IMAGE_ASPECT_COLOR_BIT,
                                                    .mipLevel = 0,
                                                    .baseArrayLayer = 0,
                                                    .layerCount = 1,
                                                },
                                            .imageOffset = {t.region.xoffset, t.region.yoffset, 0},
                                            .imageExtent = {w, h, 1},
                                        };
                                        cmd.CopyBufferToImage(resolved->vk_buffer, *dst.image,
                                                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                              region);
                                        TransitionTextureLayout(
                                            cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                                        m_stats.direct_copies++;
                                    }
                                }
                            }
                        }
                    } else if constexpr (std::is_same_v<T, CmdCopyBufferToBuffer>) {
                        end_render_pass();
                        auto src = ResolveGpuAddress(t.src_address, t.size);
                        auto dst = ResolveGpuAddress(t.dst_address, t.size);
                        if (src && dst && t.size > 0) {
                            const VkBufferCopy copy{src->offset, dst->offset, t.size};
                            cmd.CopyBuffer(src->vk_buffer, dst->vk_buffer, copy);
                            m_stats.direct_copies++;
                        }
                    } else if constexpr (std::is_same_v<T, CmdCopyTextureToTexture>) {
                        if (t.src_texture_id != 0 && t.src_texture_id <= m_textures.size() &&
                            t.dst_texture_id != 0 && t.dst_texture_id <= m_textures.size()) {
                            auto& src = m_textures[t.src_texture_id - 1];
                            auto& dst = m_textures[t.dst_texture_id - 1];
                            if (src.alive && dst.alive && t.src_mip < src.levels &&
                                t.dst_mip < dst.levels && t.src_region.width > 0 &&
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
                                    end_render_pass();
                                    TransitionTextureLayout(cmd, src,
                                                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                                    TransitionTextureLayout(cmd, dst,
                                                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                                    const VkImageAspectFlags src_asp =
                                        (src.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
                                            ? VK_IMAGE_ASPECT_DEPTH_BIT
                                            : VK_IMAGE_ASPECT_COLOR_BIT;
                                    const VkImageAspectFlags dst_asp =
                                        (dst.aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
                                            ? VK_IMAGE_ASPECT_DEPTH_BIT
                                            : VK_IMAGE_ASPECT_COLOR_BIT;
                                    if (sw == dw && sh == dh && src.vk_format == dst.vk_format &&
                                        src_asp == dst_asp) {
                                        const VkImageCopy copy{
                                            .srcSubresource = {src_asp, t.src_mip, 0, 1},
                                            .srcOffset = {t.src_region.xoffset,
                                                          t.src_region.yoffset, 0},
                                            .dstSubresource = {dst_asp, t.dst_mip, 0, 1},
                                            .dstOffset = {t.dst_region.xoffset,
                                                          t.dst_region.yoffset, 0},
                                            .extent = {sw, sh, 1},
                                        };
                                        cmd.CopyImage(*src.image,
                                                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                      *dst.image,
                                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
                                    } else if (src_asp == VK_IMAGE_ASPECT_COLOR_BIT &&
                                               dst_asp == VK_IMAGE_ASPECT_COLOR_BIT) {
                                        const VkImageBlit blit{
                                            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,
                                                               t.src_mip, 0, 1},
                                            .srcOffsets = {{t.src_region.xoffset,
                                                            t.src_region.yoffset, 0},
                                                           {t.src_region.xoffset +
                                                                t.src_region.width,
                                                            t.src_region.yoffset +
                                                                t.src_region.height,
                                                            1}},
                                            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,
                                                               t.dst_mip, 0, 1},
                                            .dstOffsets = {{t.dst_region.xoffset,
                                                            t.dst_region.yoffset, 0},
                                                           {t.dst_region.xoffset +
                                                                t.dst_region.width,
                                                            t.dst_region.yoffset +
                                                                t.dst_region.height,
                                                            1}},
                                        };
                                        cmd.BlitImage(*src.image,
                                                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                      *dst.image,
                                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, blit,
                                                      VK_FILTER_LINEAR);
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
                    } else if constexpr (std::is_same_v<T, CmdDispatchCompute>) {
                        end_render_pass();
                        if (program_id != 0 && program_id <= m_programs.size() &&
                            m_programs[program_id - 1].alive &&
                            m_programs[program_id - 1].cs_module) {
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
                            batch_descriptor_sets.push_back(std::move(dsets));

                            VkDescriptorBufferInfo ubo_info{*m_dummy_ubo, 0, 256};
                            if (bound_ubo.first != 0 && bound_ubo.second > 0) {
                                if (auto res = ResolveGpuAddress(bound_ubo.first, bound_ubo.second)) {
                                    ubo_info = {res->vk_buffer, res->offset, bound_ubo.second};
                                }
                            }
                            VkDescriptorImageInfo img_info{
                                *m_dummy_sampler, *m_dummy_image_view,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                            VkDescriptorBufferInfo ssbo_info{*m_dummy_ubo, 0, 256};
                            if (bound_ssbo.first != 0 && bound_ssbo.second > 0) {
                                if (auto res =
                                        ResolveGpuAddress(bound_ssbo.first, bound_ssbo.second)) {
                                    ssbo_info = {res->vk_buffer, res->offset, bound_ssbo.second};
                                }
                            }
                            if (prog.reflected_dsl && !prog.reflected_bindings.empty()) {
                                std::vector<VkDescriptorBufferInfo> buf_infos;
                                std::vector<VkDescriptorImageInfo> img_infos;
                                std::vector<VkWriteDescriptorSet> writes;
                                buf_infos.reserve(prog.reflected_bindings.size());
                                img_infos.reserve(prog.reflected_bindings.size());
                                writes.reserve(prog.reflected_bindings.size());
                                std::unordered_map<u32, bool> written_bindings;
                                for (const auto& rb : prog.reflected_bindings) {
                                    if (!written_bindings.emplace(rb.vk_binding, true).second) {
                                        continue;
                                    }
                                    const u32 st_idx =
                                        static_cast<u32>(ShaderStage::Compute);
                                    if (rb.kind == ReflectedBindingKind::UniformBuffer) {
                                        VkDescriptorBufferInfo bi{*m_dummy_ubo, 0, 256};
                                        if (rb.nvn_slot < bound_ubos[st_idx].size()) {
                                            const auto& b = bound_ubos[st_idx][rb.nvn_slot];
                                            if (b.first != 0 && b.second > 0) {
                                                if (auto res =
                                                        ResolveGpuAddress(b.first, b.second)) {
                                                    bi = {res->vk_buffer, res->offset, b.second};
                                                }
                                            }
                                        }
                                        buf_infos.push_back(bi);
                                        writes.push_back({
                                            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .pNext = nullptr,
                                            .dstSet = dset,
                                            .dstBinding = rb.vk_binding,
                                            .dstArrayElement = 0,
                                            .descriptorCount = 1,
                                            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                            .pImageInfo = nullptr,
                                            .pBufferInfo = &buf_infos.back(),
                                            .pTexelBufferView = nullptr,
                                        });
                                    } else if (rb.kind == ReflectedBindingKind::StorageBuffer) {
                                        VkDescriptorBufferInfo bi{*m_dummy_ubo, 0, 256};
                                        if (rb.nvn_slot < bound_ssbos[st_idx].size()) {
                                            const auto& b = bound_ssbos[st_idx][rb.nvn_slot];
                                            if (b.first != 0 && b.second > 0) {
                                                if (auto res =
                                                        ResolveGpuAddress(b.first, b.second)) {
                                                    bi = {res->vk_buffer, res->offset, b.second};
                                                }
                                            }
                                        }
                                        buf_infos.push_back(bi);
                                        writes.push_back({
                                            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .pNext = nullptr,
                                            .dstSet = dset,
                                            .dstBinding = rb.vk_binding,
                                            .dstArrayElement = 0,
                                            .descriptorCount = 1,
                                            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                            .pImageInfo = nullptr,
                                            .pBufferInfo = &buf_infos.back(),
                                            .pTexelBufferView = nullptr,
                                        });
                                    } else {
                                        VkDescriptorImageInfo ci = img_info;
                                        if (rb.nvn_slot < bound_textures[st_idx].size()) {
                                            const auto tp = bound_textures[st_idx][rb.nvn_slot];
                                            if (tp.first != 0 && tp.first <= m_textures.size() &&
                                                m_textures[tp.first - 1].alive) {
                                                ci.imageView = *m_textures[tp.first - 1].image_view;
                                                if (tp.second != 0 &&
                                                    tp.second <= m_samplers.size() &&
                                                    m_samplers[tp.second - 1].alive) {
                                                    ci.sampler = *m_samplers[tp.second - 1].sampler;
                                                }
                                            }
                                        }
                                        img_infos.push_back(ci);
                                        writes.push_back({
                                            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .pNext = nullptr,
                                            .dstSet = dset,
                                            .dstBinding = rb.vk_binding,
                                            .dstArrayElement = 0,
                                            .descriptorCount = 1,
                                            .descriptorType =
                                                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                            .pImageInfo = &img_infos.back(),
                                            .pBufferInfo = nullptr,
                                            .pTexelBufferView = nullptr,
                                        });
                                    }
                                }
                                if (!writes.empty()) {
                                    m_device.GetLogical().UpdateDescriptorSets(writes, {});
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
                            cmd.Dispatch(t.groups_x, t.groups_y, t.groups_z);
                            m_stats.direct_dispatches++;
                        }
                    }
                },
                token);
        }
    }

    end_render_pass();
    cmd.End();

    vk::Fence fence = m_device.GetLogical().CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkCommandBuffer raw_cmd = cmd_alloc[0];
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

    queue.last_submitted_tick = submission_tick;
    queue.in_flight.push_back(SubmittedBatch{
        .tick = submission_tick,
        .fence = std::move(fence),
        .cmdbuf_alloc = std::move(cmd_alloc),
        .descriptor_sets = std::move(batch_descriptor_sets),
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
    case Format::RG16F:
        return VK_FORMAT_R16G16_SFLOAT;
    case Format::RG32F:
        return VK_FORMAT_R32G32_SFLOAT;
    case Format::RGB32F:
        return VK_FORMAT_R32G32B32_SFLOAT;
    case Format::RGBA8:
        return VK_FORMAT_R8G8B8A8_UNORM;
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
        // Official NVN ASTC LDR formats: 114..127 (UNORM), 128..141 (SRGB).
        // Desktop Vulkan GPUs without native ASTC use RGBA8 backing (software decode in Phase 6d).
        if (raw >= 114U && raw <= 127U) {
            return VK_FORMAT_R8G8B8A8_UNORM;
        }
        if (raw >= 128U && raw <= 141U) {
            return VK_FORMAT_R8G8B8A8_SRGB;
        }
        return VK_FORMAT_UNDEFINED;
    }
    }
}

u32 DirectNvnRuntime::BytesPerPixel(Format fmt) {
    switch (fmt) {
    case Format::R8:
    case Format::R8SN:
    case Format::R8UI:
    case Format::R8I:
        return 1;
    case Format::R16F:
    case Format::R16:
    case Format::R16SN:
    case Format::R16UI:
    case Format::R16I:
    case Format::RG8:
    case Format::RGB565:
    case Format::Depth16:
        return 2;
    case Format::R32F:
    case Format::R32UI:
    case Format::R32I:
    case Format::RG16F:
    case Format::RGBA8:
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
    case Format::RG32F:
    case Format::RGBA16F:
    case Format::Depth32FStencil8:
        return 8;
    case Format::RGB32F:
        return 12;
    case Format::RGBA32F:
        return 16;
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
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case WrapMode::Clamp:
    case WrapMode::ClampToEdge:
    default:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

} // namespace VideoCore::DirectNvn
