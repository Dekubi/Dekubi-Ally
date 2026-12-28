// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/common_types.h"
#include "video_core/direct_nvn/command_buffer.h"
#include "video_core/direct_nvn/guest_abi.h"
#include "video_core/direct_nvn/nvn_types.h"
#include "video_core/direct_nvn/shader_translator.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace VideoCore::DirectNvn {

namespace vk = Vulkan::vk;

/// Independent Direct NVN HLE Runtime targeting Vulkan directly.
/// Depends only on Vulkan::Device + Vulkan::MemoryAllocator + GuestMemoryView,
/// completely bypassing Tegra::GPU / DmaPusher / Maxwell3D low-level command decoding.
class DirectNvnRuntime {
public:
    DirectNvnRuntime(const Vulkan::Device& device, Vulkan::MemoryAllocator& memory_allocator,
                     std::mutex* submit_mutex = nullptr);
    ~DirectNvnRuntime();

    DirectNvnRuntime(const DirectNvnRuntime&) = delete;
    DirectNvnRuntime& operator=(const DirectNvnRuntime&) = delete;

    // --- Device ---
    bool DeviceInitialize(u64 device_vaddr, const DeviceBuilderPod& builder, GuestMemoryView& mem);
    void DeviceFinalize(u64 device_vaddr, GuestMemoryView& mem);
    bool DeviceGetInteger(u64 device_vaddr, u32 pname, s32& out_value, const GuestMemoryView& mem);
    NvnTextureHandle DeviceGetTextureHandle(u64 device_vaddr, s32 texture_id, s32 sampler_id,
                                            const GuestMemoryView& mem) const;
    void DeviceSetWindowOriginMode(u64 device_vaddr, u32 mode, const GuestMemoryView& mem);
    void DeviceSetDepthMode(u64 device_vaddr, u32 mode, const GuestMemoryView& mem);

    // --- Queue & Sync ---
    bool QueueInitialize(u64 queue_vaddr, const QueueBuilderPod& builder, GuestMemoryView& mem);
    void QueueFinalize(u64 queue_vaddr, GuestMemoryView& mem);
    void QueueSubmitCommands(u64 queue_vaddr, s32 num_commands,
                             std::span<const NvnCommandHandle> handles, GuestMemoryView& mem);
    void QueueFlush(u64 queue_vaddr, const GuestMemoryView& mem);
    void QueueFinish(u64 queue_vaddr, const GuestMemoryView& mem);
    void QueueFenceSync(u64 queue_vaddr, u64 sync_vaddr, SyncCondition condition, u32 flags,
                        GuestMemoryView& mem);
    bool QueueWaitSync(u64 queue_vaddr, u64 sync_vaddr, const GuestMemoryView& mem);
    void QueuePresentTexture(u64 queue_vaddr, u64 window_vaddr, s32 texture_index,
                             GuestMemoryView& mem);

    bool SyncInitialize(u64 sync_vaddr, u64 device_vaddr, GuestMemoryView& mem);
    void SyncFinalize(u64 sync_vaddr, GuestMemoryView& mem);
    SyncWaitResult SyncWait(u64 sync_vaddr, u64 timeout_ns, const GuestMemoryView& mem);

    // --- Memory Pools & Buffers ---
    bool MemoryPoolInitialize(u64 pool_vaddr, const MemoryPoolBuilderPod& builder,
                              GuestMemoryView& mem);
    void MemoryPoolFinalize(u64 pool_vaddr, GuestMemoryView& mem);
    u64 MemoryPoolMap(u64 pool_vaddr, const GuestMemoryView& mem) const;
    void MemoryPoolFlushMappedRange(u64 pool_vaddr, s64 offset, u64 size,
                                    const GuestMemoryView& mem);
    void MemoryPoolInvalidateMappedRange(u64 pool_vaddr, s64 offset, u64 size,
                                         GuestMemoryView& mem);
    NvnBufferAddress MemoryPoolGetBufferAddress(u64 pool_vaddr, const GuestMemoryView& mem) const;
    u64 MemoryPoolGetSize(u64 pool_vaddr, const GuestMemoryView& mem) const;
    u32 MemoryPoolGetFlags(u64 pool_vaddr, const GuestMemoryView& mem) const;

    bool BufferInitialize(u64 buffer_vaddr, const BufferBuilderPod& builder, GuestMemoryView& mem);
    void BufferFinalize(u64 buffer_vaddr, GuestMemoryView& mem);
    NvnBufferAddress BufferGetAddress(u64 buffer_vaddr, const GuestMemoryView& mem) const;
    u64 BufferGetSize(u64 buffer_vaddr, const GuestMemoryView& mem) const;
    u64 BufferMap(u64 buffer_vaddr, const GuestMemoryView& mem) const;
    u64 BufferGetMemoryPool(u64 buffer_vaddr, const GuestMemoryView& mem) const;
    s64 BufferGetMemoryOffset(u64 buffer_vaddr, const GuestMemoryView& mem) const;
    void BufferFlushMappedRange(u64 buffer_vaddr, s64 offset, u64 size, const GuestMemoryView& mem);

    // --- Textures, Samplers & Windows ---
    u64 TextureBuilderGetStorageSize(const TextureBuilderPod& builder) const;
    u64 TextureBuilderGetStorageAlignment(const TextureBuilderPod& builder) const;
    bool TextureInitialize(u64 texture_vaddr, const TextureBuilderPod& builder,
                           GuestMemoryView& mem);
    void TextureFinalize(u64 texture_vaddr, GuestMemoryView& mem);
    u64 TextureGetMemoryPool(u64 texture_vaddr, const GuestMemoryView& mem) const;
    s64 TextureGetMemoryOffset(u64 texture_vaddr, const GuestMemoryView& mem) const;
    u32 TextureGetTarget(u64 texture_vaddr, const GuestMemoryView& mem) const;
    u32 TextureGetFlags(u64 texture_vaddr, const GuestMemoryView& mem) const;
    u32 TextureGetFormat(u64 texture_vaddr, const GuestMemoryView& mem) const;
    s32 TextureGetLevels(u64 texture_vaddr, const GuestMemoryView& mem) const;
    s32 TextureGetSamples(u64 texture_vaddr, const GuestMemoryView& mem) const;
    u64 TextureGetStorageSize(u64 texture_vaddr, const GuestMemoryView& mem) const;
    void TextureWriteTexels(u64 texture_vaddr, const TextureViewPod* view, const CopyRegion& region,
                            u64 data_vaddr, const GuestMemoryView& mem);

    bool SamplerInitialize(u64 sampler_vaddr, const SamplerBuilderPod& builder,
                           GuestMemoryView& mem);
    void SamplerFinalize(u64 sampler_vaddr, GuestMemoryView& mem);
    std::optional<SamplerBuilderPod> SamplerGetParams(u64 sampler_vaddr,
                                                      const GuestMemoryView& mem) const;
    bool EventInitialize(u64 event_vaddr, const EventBuilderPod& builder, GuestMemoryView& mem);
    bool ProgramInitializeFromBuilder(u64 program_vaddr, const ProgramBuilderPod& builder,
                                      GuestMemoryView& mem);
    u64 CommandBufferGetCommandMemoryUsed(u64 cmd_vaddr, const GuestMemoryView& mem) const;
    u64 CommandBufferGetControlMemoryUsed(u64 cmd_vaddr, const GuestMemoryView& mem) const;

    bool TexturePoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64 offset, s32 num_descriptors,
                               GuestMemoryView& mem);
    void TexturePoolFinalize(u64 pool_vaddr, GuestMemoryView& mem);
    void TexturePoolRegisterTexture(u64 pool_vaddr, s32 slot_id, u64 texture_vaddr,
                                    const GuestMemoryView& mem);

    bool SamplerPoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64 offset, s32 num_descriptors,
                               GuestMemoryView& mem);
    void SamplerPoolFinalize(u64 pool_vaddr, GuestMemoryView& mem);
    void SamplerPoolRegisterSampler(u64 pool_vaddr, s32 slot_id, u64 sampler_vaddr,
                                    const GuestMemoryView& mem);

    bool WindowInitialize(u64 window_vaddr, const WindowBuilderPod& builder, GuestMemoryView& mem);
    void WindowFinalize(u64 window_vaddr, GuestMemoryView& mem);
    void WindowSetCrop(u64 window_vaddr, s32 x, s32 y, s32 w, s32 h, const GuestMemoryView& mem);
    s32 WindowGetPresentInterval(u64 window_vaddr, const GuestMemoryView& mem) const;
    WindowAcquireTextureResult WindowAcquireTexture(u64 window_vaddr, u64 sync_vaddr,
                                                    s32& out_index, GuestMemoryView& mem);

    // --- Programs ---
    bool ProgramInitialize(u64 program_vaddr, u64 device_vaddr, GuestMemoryView& mem);
    void ProgramFinalize(u64 program_vaddr, GuestMemoryView& mem);
    bool ProgramSetShaders(u64 program_vaddr, s32 count,
                           std::span<const ShaderDataGuest> stages, const GuestMemoryView& mem);

    // --- Command Buffers ---
    bool CommandBufferInitialize(u64 cmd_vaddr, u64 device_vaddr, GuestMemoryView& mem);
    void CommandBufferFinalize(u64 cmd_vaddr, GuestMemoryView& mem);
    void CommandBufferAddCommandMemory(u64 cmd_vaddr, u64 pool_vaddr, s64 offset, u64 size,
                                       const GuestMemoryView& mem);
    void CommandBufferAddControlMemory(u64 cmd_vaddr, u64 mem_vaddr, u64 size,
                                       const GuestMemoryView& mem);
    void CommandBufferBeginRecording(u64 cmd_vaddr, const GuestMemoryView& mem);
    NvnCommandHandle CommandBufferEndRecording(u64 cmd_vaddr, const GuestMemoryView& mem);
    bool CommandBufferIsRecording(u64 cmd_vaddr, const GuestMemoryView& mem) const;
    void CommandBufferPushToken(u64 cmd_vaddr, CommandToken token, const GuestMemoryView& mem);

    // --- Handle Resolution Helpers (for GuestAbiDispatcher) ---
    std::optional<u32> ResolveTextureId(u64 texture_vaddr, const GuestMemoryView& mem) const;
    std::optional<u32> ResolveSamplerId(u64 sampler_vaddr, const GuestMemoryView& mem) const;
    std::optional<u32> ResolveTexturePoolId(u64 pool_vaddr, const GuestMemoryView& mem) const;
    std::optional<u32> ResolveSamplerPoolId(u64 pool_vaddr, const GuestMemoryView& mem) const;
    std::optional<u32> ResolveProgramId(u64 program_vaddr, const GuestMemoryView& mem) const;

    // --- Interval Table Query (exposed for unit tests) ---
    struct ResolvedBuffer {
        u32 pool_id = 0;
        VkBuffer vk_buffer = VK_NULL_HANDLE;
        u64 offset = 0;
        u64 remaining_size = 0;
    };
    std::optional<ResolvedBuffer> ResolveGpuAddress(NvnBufferAddress address,
                                                    u64 access_size = 0) const;

    // --- Headless Presentation Readback & Live Emulator Presentation Bridge ---
    using PresentCallback = std::function<void(VkImage image, VkImageView view, VkFormat format,
                                               u32 width, u32 height)>;
    void SetPresentCallback(PresentCallback callback);
    void SetQueueSubmitMutex(std::mutex* submit_mutex) noexcept;

    bool ReadLastPresentedPixels(u64 window_vaddr, const GuestMemoryView& mem,
                                 std::vector<u8>& out_rgba, u32& out_width, u32& out_height) const;

    const DirectNvnStats& Stats() const noexcept { return m_stats; }
    DirectNvnStats& MutableStats() noexcept { return m_stats; }

    void RecordUnsupportedProc(std::string_view name);
    void RecordUnsupportedCall(std::string_view name);

private:
    struct DeviceEntry {
        u32 generation = 0;
        bool alive = false;
        u32 flags = 0;
        u32 window_origin_mode = 0;
        u32 depth_mode = 0;
    };

    struct MemoryPoolEntry {
        u32 generation = 0;
        bool alive = false;
        u64 guest_vaddr = 0;
        u64 size = 0;
        u32 flags = 0;
        NvnBufferAddress gpu_base = 0;
        vk::Buffer vk_buffer;
        bool host_visible = false;
    };

    struct BufferEntry {
        u32 generation = 0;
        bool alive = false;
        u32 pool_id = 0;
        u32 pool_generation = 0;
        u64 pool_vaddr = 0;
        u64 offset = 0;
        u64 size = 0;
        NvnBufferAddress gpu_addr = 0;
    };

    struct TextureEntry {
        u32 generation = 0;
        bool alive = false;
        u32 pool_id = 0;
        u64 pool_vaddr = 0;
        u64 pool_offset = 0;
        TextureTarget target = TextureTarget::Target2D;
        Format format = Format::RGBA8;
        u32 flags = 0;
        VkFormat vk_format = VK_FORMAT_R8G8B8A8_UNORM;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        u32 width = 1;
        u32 height = 1;
        u32 depth = 1;
        u32 levels = 1;
        u32 samples = 0;
        u64 storage_size = 0;
        VkImageLayout current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        vk::Image image;
        vk::ImageView image_view;
    };

    struct SamplerEntry {
        u32 generation = 0;
        bool alive = false;
        SamplerBuilderPod params{};
        vk::Sampler sampler;
    };

    struct EventEntry {
        u32 generation = 0;
        bool alive = false;
        u64 pool_vaddr = 0;
        s64 offset = 0;
        u32 value = 0;
    };

    struct TexturePoolEntry {
        u32 generation = 0;
        bool alive = false;
        std::vector<u32> slots; // slot_id -> 1-based texture_id (0 = empty)
    };

    struct SamplerPoolEntry {
        u32 generation = 0;
        bool alive = false;
        std::vector<u32> slots; // slot_id -> 1-based sampler_id (0 = empty)
    };

    struct ProgramEntry {
        u32 generation = 0;
        bool alive = false;
        vk::ShaderModule vs_module;
        vk::ShaderModule fs_module;
        vk::ShaderModule cs_module;
        u64 vs_hash = 0;
        u64 fs_hash = 0;
        u64 cs_hash = 0;
        std::vector<ReflectedBinding> reflected_bindings;
        vk::DescriptorSetLayout reflected_dsl;
        vk::PipelineLayout reflected_pipeline_layout;
    };

    struct CommandBufferEntry {
        u32 generation = 0;
        bool alive = false;
        bool recording = false;
        u64 command_mem_size = 0;
        u64 control_mem_size = 0;
        std::vector<CommandToken> current_tokens;
        std::vector<NvnCommandHandle> owned_handles;
    };

    struct SubmittedBatch {
        u64 tick = 0;
        vk::Fence fence;
        vk::CommandBuffers cmdbuf_alloc;
        std::vector<vk::DescriptorSets> descriptor_sets;
        std::vector<vk::Buffer> transient_buffers;
    };

    struct QueueEntry {
        u32 generation = 0;
        bool alive = false;
        u64 last_submitted_tick = 0;
        u64 completed_tick = 0;
        u32 bound_tex_pool_id = 0;
        u32 bound_smp_pool_id = 0;
        std::vector<SubmittedBatch> in_flight;
    };

    struct SyncEntry {
        u32 generation = 0;
        bool alive = false;
        u32 queue_id = 0;
        u32 queue_generation = 0;
        u64 tick = 0;
        bool signaled = false;
    };

    struct WindowEntry {
        u32 generation = 0;
        bool alive = false;
        std::vector<u32> texture_ids;
        std::vector<u64> slot_last_present_tick;
        u32 next_acquire_slot = 0;
        s32 present_interval = 1;
        s32 crop_x = 0;
        s32 crop_y = 0;
        s32 crop_w = 0;
        s32 crop_h = 0;
        u32 last_presented_width = 0;
        u32 last_presented_height = 0;
        std::vector<u8> last_presented_rgba;
    };

    struct DeferredResource {
        u64 retired_tick = 0;
        vk::Buffer buffer;
        vk::Image image;
        vk::ImageView image_view;
        vk::Sampler sampler;
        vk::ShaderModule shader;
        vk::Framebuffer framebuffer;
        vk::DescriptorSetLayout descriptor_set_layout;
        vk::PipelineLayout pipeline_layout;
    };

    static constexpr u32 kMaxMrtAttachments = 4;

    struct RenderPassKey {
        u32 num_colors = 0;
        std::array<VkFormat, kMaxMrtAttachments> color_formats{
            VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        bool load_color = true;
        bool load_depth = true;
        bool operator==(const RenderPassKey&) const = default;
    };

    struct PipelineKey {
        u64 vs_hash = 0;
        u64 fs_hash = 0;
        u32 num_colors = 0;
        std::array<VkFormat, kMaxMrtAttachments> color_formats{
            VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        DrawPrimitive topology = DrawPrimitive::Triangles;
        u32 attrib_count = 0;
        std::array<VertexAttribStatePod, kMaxVertexAttribs> attribs{};
        u32 stream_count = 0;
        std::array<VertexStreamStatePod, kMaxVertexStreams> streams{};
        BlendStatePod blend{};
        ColorStatePod color{};
        ChannelMaskStatePod channel_mask{};
        MultisampleStatePod multisample{};
        DepthStencilStatePod depth_stencil{};
        PolygonStatePod polygon{};
        bool operator==(const PipelineKey&) const = default;
    };

    // Validation helpers
    bool WriteHeader(u64 vaddr, u32 magic, u32 id, u32 generation, GuestMemoryView& mem);
    std::optional<OpaqueObjectHeader> ReadAndVerifyHeader(u64 vaddr, u32 expected_magic,
                                                          const GuestMemoryView& mem) const;
    void ClearHeader(u64 vaddr, GuestMemoryView& mem);

    // Vulkan helpers
    u64 SafeCompletedTick() const noexcept;
    void PollQueueCompletions(QueueEntry& queue);
    void WaitQueueTick(QueueEntry& queue, u64 target_tick);
    bool WaitQueueTickTimed(QueueEntry& queue, u64 target_tick, u64 timeout_ns);
    void ReclaimDeferredResources(u64 completed_tick);
    void InitSharedLayouts();
    vk::DescriptorPool CreateDescriptorPoolChunk();
    vk::DescriptorSets AllocateDescriptorSet(VkDescriptorSetLayout dsl = VK_NULL_HANDLE);
    void RebuildProgramReflectedLayouts(ProgramEntry& prog);
    void SubmitGraphicsQueue(const VkSubmitInfo& submit_info, VkFence fence);
    VkRenderPass GetOrCreateRenderPass(const RenderPassKey& key);
    VkPipeline GetOrCreateGraphicsPipeline(const PipelineKey& key, const ProgramEntry& prog,
                                           VkRenderPass render_pass, VkPipelineLayout layout);
    VkPipeline GetOrCreateComputePipeline(const ProgramEntry& prog, VkPipelineLayout layout);
    void TransitionTextureLayout(vk::CommandBuffer cmdbuf, TextureEntry& tex,
                                 VkImageLayout new_layout);

    static VkFormat ToVkFormat(Format fmt);
    static u32 BytesPerPixel(Format fmt);
    static bool IsDepthFormat(Format fmt);
    static VkPrimitiveTopology ToVkTopology(DrawPrimitive mode);
    static VkCompareOp ToVkCompareOp(CompareFunc fn);
    static VkBlendFactor ToVkBlendFactor(BlendFunc fn);
    static VkBlendOp ToVkBlendOp(BlendEquation eq);
    static VkCullModeFlags ToVkCullMode(Face face);
    static VkFrontFace ToVkFrontFace(FrontFace ff);
    static VkFilter ToVkMinFilter(MinFilter f);
    static VkFilter ToVkMagFilter(MagFilter f);
    static VkSamplerAddressMode ToVkWrapMode(WrapMode w);

    const Vulkan::Device& m_device;
    Vulkan::MemoryAllocator& m_memory_allocator;
    mutable std::recursive_mutex m_mutex;
    std::mutex* m_external_submit_mutex = nullptr;
    PresentCallback m_present_callback;

    vk::CommandPool m_command_pool;
    std::vector<vk::DescriptorPool> m_descriptor_pools;
    vk::DescriptorSetLayout m_descriptor_set_layout;
    vk::PipelineLayout m_pipeline_layout;
    vk::PipelineCache m_pipeline_cache;
    vk::Buffer m_dummy_ubo;
    vk::Image m_dummy_image;
    vk::ImageView m_dummy_image_view;
    vk::Sampler m_dummy_sampler;

    u32 m_next_generation = 1;
    NvnBufferAddress m_next_gpu_va = 0x1'0000'0000ULL;
    u64 m_next_command_handle = 1;
    u64 m_global_submitted_tick = 0;

    std::vector<DeviceEntry> m_devices;
    std::vector<QueueEntry> m_queues;
    std::vector<MemoryPoolEntry> m_pools;
    std::map<NvnBufferAddress, u32> m_pool_intervals; // gpu_base -> 1-based pool_id
    std::vector<BufferEntry> m_buffers;
    std::vector<TextureEntry> m_textures;
    std::vector<SamplerEntry> m_samplers;
    std::vector<TexturePoolEntry> m_texture_pools;
    std::vector<SamplerPoolEntry> m_sampler_pools;
    std::vector<ProgramEntry> m_programs;
    std::vector<CommandBufferEntry> m_cmd_buffers;
    std::unordered_map<NvnCommandHandle, RecordedCommandList> m_recorded_lists;
    std::vector<SyncEntry> m_syncs;
    std::vector<EventEntry> m_events;
    std::vector<WindowEntry> m_windows;

    std::vector<std::pair<RenderPassKey, vk::RenderPass>> m_render_passes;
    std::vector<std::pair<PipelineKey, vk::Pipeline>> m_pipelines;
    std::vector<std::pair<u64, vk::Pipeline>> m_compute_pipelines;
    std::vector<DeferredResource> m_deferred_destruction;

    DirectNvnStats m_stats{};
};

} // namespace VideoCore::DirectNvn
