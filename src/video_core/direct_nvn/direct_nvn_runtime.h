// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/icl/interval_set.hpp>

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
    void QueueFinish(u64 queue_vaddr, GuestMemoryView& mem);
    void QueueFenceSync(u64 queue_vaddr, u64 sync_vaddr, SyncCondition condition, u32 flags,
                        GuestMemoryView& mem);
    bool QueueWaitSync(u64 queue_vaddr, u64 sync_vaddr, const GuestMemoryView& mem);
    void QueuePresentTexture(u64 queue_vaddr, u64 window_vaddr, s32 texture_index,
                             GuestMemoryView& mem);

    bool SyncInitialize(u64 sync_vaddr, u64 device_vaddr, GuestMemoryView& mem);
    void SyncFinalize(u64 sync_vaddr, GuestMemoryView& mem);
    SyncWaitResult SyncWait(u64 sync_vaddr, u64 timeout_ns, GuestMemoryView& mem);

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
    void BufferInvalidateMappedRange(u64 buffer_vaddr, s64 offset, u64 size, GuestMemoryView& mem);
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
    struct TextureInfo {
        u32 width = 0;
        u32 height = 0;
        u32 depth = 0;
        std::array<u8, 4> swizzle{};
        NvnBufferAddress gpu_address = 0;
        u32 depth_stencil_mode = 0;
        u32 stride = 0;
    };
    std::optional<TextureInfo> TextureGetInfo(u64 texture_vaddr, const GuestMemoryView& mem) const;
    void TextureWriteTexels(u64 texture_vaddr, const TextureViewPod* view, const CopyRegion& region,
                            u64 data_vaddr, const GuestMemoryView& mem);

    bool SamplerInitialize(u64 sampler_vaddr, const SamplerBuilderPod& builder,
                           GuestMemoryView& mem);
    void SamplerFinalize(u64 sampler_vaddr, GuestMemoryView& mem);
    std::optional<SamplerBuilderPod> SamplerGetParams(u64 sampler_vaddr,
                                                      const GuestMemoryView& mem) const;
    bool EventInitialize(u64 event_vaddr, const EventBuilderPod& builder, GuestMemoryView& mem);
    void FinalizeCommandHandle(NvnCommandHandle handle);
    void EventFinalize(u64 event_vaddr, GuestMemoryView& mem);
    /// Guest address of the event's value, 0 when the event is invalid.
    u64 EventGetStorage(u64 event_vaddr, const GuestMemoryView& mem) const;
    /// nvnEventSignal: the guest CPU writes the event's value.
    void EventSignal(u64 event_vaddr, u32 value, GuestMemoryView& mem);
    bool ProgramInitializeFromBuilder(u64 program_vaddr, const ProgramBuilderPod& builder,
                                      GuestMemoryView& mem);
    u64 CommandBufferGetCommandMemoryUsed(u64 cmd_vaddr, const GuestMemoryView& mem) const;
    u64 CommandBufferGetControlMemoryUsed(u64 cmd_vaddr, const GuestMemoryView& mem) const;

    bool TexturePoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64 offset, s32 num_descriptors,
                               GuestMemoryView& mem);
    void TexturePoolFinalize(u64 pool_vaddr, GuestMemoryView& mem);
    void TexturePoolRegisterTexture(u64 pool_vaddr, s32 slot_id, u64 texture_vaddr,
                                    const GuestMemoryView& mem, const TextureViewPod& view = {});
    struct TexturePoolInfo {
        u64 mem_pool_vaddr = 0;
        s64 offset = 0;
        u32 num_descriptors = 0;
    };
    TexturePoolInfo TexturePoolGetInfo(u64 pool_vaddr, const GuestMemoryView& mem) const;

    bool SamplerPoolInitialize(u64 pool_vaddr, u64 mem_pool_vaddr, s64 offset, s32 num_descriptors,
                               GuestMemoryView& mem);
    void SamplerPoolFinalize(u64 pool_vaddr, GuestMemoryView& mem);
    void SamplerPoolRegisterSampler(u64 pool_vaddr, s32 slot_id, u64 sampler_vaddr,
                                    const GuestMemoryView& mem);

    bool WindowInitialize(u64 window_vaddr, const WindowBuilderPod& builder, GuestMemoryView& mem);
    void WindowFinalize(u64 window_vaddr, GuestMemoryView& mem);
    void WindowSetCrop(u64 window_vaddr, s32 x, s32 y, s32 w, s32 h, const GuestMemoryView& mem);
    void WindowSetPresentInterval(u64 window_vaddr, s32 interval, const GuestMemoryView& mem);
    void WindowSetNumActiveTextures(u64 window_vaddr, s32 count, const GuestMemoryView& mem);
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
    // The caller's table lock is enough for these: they must not wait for a replay (m_mutex).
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
    std::optional<ResolvedBuffer> ResolveGpuAddress(NvnBufferAddress address, u64 access_size,
                                                    const GuestMemoryView& mem);
    /// The same without making the pool's buffer: for reading the guest's own memory.
    std::optional<ResolvedBuffer> LocateGpuAddress(NvnBufferAddress address,
                                                   u64 access_size) const;

    // --- Headless Presentation Readback & Live Emulator Presentation Bridge ---
    using PresentCallback = std::function<void(VkImage image, VkImageView view, VkFormat format,
                                               u32 width, u32 height)>;
    void SetPresentCallback(PresentCallback callback);
    void SetQueueSubmitMutex(std::mutex* submit_mutex) noexcept;

    bool ReadLastPresentedPixels(u64 window_vaddr, const GuestMemoryView& mem,
                                 std::vector<u8>& out_rgba, u32& out_width, u32& out_height) const;

    /// Replays on a thread of its own from here on, which reads guest memory through `memory`.
    void StartReplayThread(std::unique_ptr<GuestMemoryView> memory);

    /// While it lives, no other thread replays, and all work that can run has run.
    class ReplayOwner {
    public:
        explicit ReplayOwner(DirectNvnRuntime& runtime, const GuestMemoryView& mem);
        ~ReplayOwner();
        ReplayOwner(const ReplayOwner&) = delete;
        ReplayOwner& operator=(const ReplayOwner&) = delete;

    private:
        DirectNvnRuntime& m_runtime;
        std::unique_lock<std::recursive_mutex> m_lock;
        bool m_owns = false;
    };

    /// When the present just recorded may return, for its present interval; zero without one.
    std::chrono::steady_clock::time_point TakePresentTime() noexcept {
        return m_present_time.exchange({});
    }

    const DirectNvnStats& Stats() const noexcept { return m_stats; }
    DirectNvnStats& MutableStats() noexcept { return m_stats; }

    void RecordUnsupportedProc(std::string_view name);
    void RecordUnsupportedCall(std::string_view name);

private:
    struct DeviceEntry {
        u32 generation = 0;
        bool alive = false;
        u32 flags = 0;
        WindowOriginMode window_origin_mode = WindowOriginMode::LowerLeft;
        DepthMode depth_mode = DepthMode::NearIsNegativeW;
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
        // System memory copy of what the game reads back: [read_begin, read_end) of the pool, copied
        // after each submission that may have changed the pool. The CPU reads video memory far too slowly.
        vk::Buffer read_back;
        u64 read_begin = 0;
        u64 read_end = 0;
        u64 read_tick = 0;  // submission with the last copy
        // CPU bytes that read_back only has once the submission with this tick is done (kNextTick:
        // the next one). Until then guest memory is right and is not replaced.
        std::map<u64, boost::icl::interval_set<u64>> sent;
        bool changed = false;     // by the CPU since the last copy to read_back
        bool gpu_changed = false; // by the submission being replayed, only used by the replay
        // Cached pools: guest bytes as last sent to the GPU, in chunks made on first use.
        std::vector<std::unique_ptr<u8[]>> cpu_copy;
        // Where the GPU may ever have written: there cpu_copy does not tell what the GPU has.
        boost::icl::interval_set<u64> gpu_written;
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

    enum class ViewUse : u32 { Sampled, Storage, Attachment };
    struct CachedView {
        TextureViewPod pod{};
        ViewUse use = ViewUse::Sampled;
        std::optional<Shader::TextureType> shader_type;
        vk::ImageView view;
    };

    /// What the texture's memory holds. Textures made alike in the same memory share it. Only for
    /// the replay's owner.
    struct TextureContents {
        VkImageLayout current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        // Tiled texels in pool memory, copied to the image before its first use.
        u32 packaged_size = 0; // 0 = none, or the GPU wrote the image first
        u64 linear_upload_tick = 0;
        bool gpu_written = false; // the image is newer than the pool
        vk::Image image;
        vk::ImageView image_view;
        std::vector<CachedView> views;
    };

    struct TextureEntry {
        u32 generation = 0;
        bool alive = false;
        TextureBuilderPod builder{};
        u32 pool_id = 0;
        u32 pool_generation = 0;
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
        std::array<u8, 4> swizzle{2, 3, 4, 5};
        u32 depth_stencil_mode = 0;
        u32 layers = 1; // array layers (faces included); depth is only for 3D images
        bool storage = false;
        u32 initial_packaged_size = 0;
        std::optional<u32> packaged_block_height_log2; // the default when the game gave no layout
        std::vector<u8> packaged_data; // the texels when they are not in the pool already
        // Linear texture (row pitch in bytes, 0 = tiled): the CPU writes its texels in the pool.
        u32 stride = 0;
        // Made at the first use: games initialize thousands of textures long before drawing them.
        VkImageCreateInfo image_info{};
        std::shared_ptr<TextureContents> gpu;
    };

    struct SamplerEntry {
        u32 generation = 0;
        bool alive = false;
        SamplerBuilderPod params{};
        VkSampler sampler = VK_NULL_HANDLE; // owned by m_sampler_cache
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
        struct Slot {
            u32 texture_id = 0; // 1-based, 0 = empty
            u32 generation = 0;
            TextureViewPod view{};
        };
        TexturePoolInfo info{};
        std::vector<Slot> slots;
    };

    struct SamplerPoolEntry {
        u32 generation = 0;
        bool alive = false;
        std::vector<u32> slots; // slot_id -> 1-based sampler_id (0 = empty)
    };

    /// SPIR-V shared by every program that has the same shader. Vulkan modules only exist while a
    /// pipeline is built from them: a game may set 15,000 shaders and draw with a few hundred.
    using SharedSpirv = std::shared_ptr<const std::vector<u32>>;

    struct ProgramEntry {
        u32 generation = 0;
        bool alive = false;
        SharedSpirv vs_spirv;
        SharedSpirv fs_spirv;
        SharedSpirv cs_spirv;
        SharedSpirv ts_spirv;
        SharedSpirv ms_spirv;
        u64 vs_hash = 0; // the mesh and task modules' for a mesh program
        u64 fs_hash = 0;
        u64 cs_hash = 0;
        u32 device_id = 0;
        std::vector<ReflectedBinding> reflected_bindings;
        ComputeConstantsLayout compute_constants{};
        // Kept to translate the program again with its bindings.
        std::vector<ShaderDataGuest> stages;
        std::vector<std::array<u8, kNvnGlslcControlSize>> controls; // the game may free its copy
        bool needs_live_bindings = false;
        u32 live_translations = 0;
        std::set<LiveBindings::Constant> pointers;
        std::set<LiveBindings::Constant> null_constants;
        std::set<LiveBindings::Slot> integer_slots;
        std::array<Shader::AttributeType, 32> vertex_inputs{}; // as the vertex shader has them
        u32 used_vertex_inputs = 0;                            // bit per location it reads
        vk::DescriptorSetLayout reflected_dsl;
        vk::PipelineLayout reflected_pipeline_layout;
    };

    struct CommandBufferEntry {
        u32 generation = 0;
        bool alive = false;
        bool recording = false;
        // Current chunk from AddCommandMemory / AddControlMemory and how much of it is used.
        u32 command_pool_id = 0;
        u64 command_chunk_serial = 0;
        u64 command_chunk_offset = 0;
        u64 command_mem_size = 0;
        u64 command_mem_used = 0;
        u64 control_mem_size = 0;
        u64 control_mem_used = 0;
        u64 recording_start = 0;
        std::vector<CommandToken> current_tokens;
        std::vector<NvnCommandHandle> owned_handles; // only lists recorded without command memory
    };

    /// Command memory a recorded list lives in. NVN handles point into that memory: they outlive the
    /// NVNcommandBuffer and die when the memory is recorded over.
    struct ListMemory {
        u64 end = 0;
        u64 chunk_serial = 0;
        NvnCommandHandle handle = 0;
    };

    /// vk::CommandBuffers never gives its buffers back to the pool.
    struct CommandBufferDeleter {
        VkDevice device = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        const vk::DeviceDispatch* dld = nullptr;
        void operator()(VkCommandBuffer buffer) const noexcept {
            dld->vkFreeCommandBuffers(device, pool, 1, &buffer);
        }
    };
    using OwnedCommandBuffer =
        std::unique_ptr<std::remove_pointer_t<VkCommandBuffer>, CommandBufferDeleter>;

    struct SubmittedBatch {
        u64 tick = 0;
        std::shared_ptr<vk::Fence> fence; // a waiting thread keeps it alive
        OwnedCommandBuffer cmdbuf_alloc;
        std::vector<OwnedCommandBuffer> started_parts; // submitted before it, same tick
        std::vector<vk::Buffer> transient_buffers;
        bool done = false; // the replay may free what it holds
    };

    struct QueueEntry {
        u32 generation = 0;
        bool alive = false;
        u32 device_id = 0;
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
        struct SlotPresent {
            u32 queue_id = 0;
            u32 queue_generation = 0;
            u64 tick = 0;
        };
        std::vector<SlotPresent> slot_last_present;
        u32 num_active = 0;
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
        vk::Framebuffer framebuffer;
        vk::DescriptorSetLayout descriptor_set_layout;
        vk::PipelineLayout pipeline_layout;
        vk::DescriptorPool descriptor_pool;
    };

    static constexpr u32 kMaxMrtAttachments = 8;

    struct RenderPassKey {
        u32 num_colors = 0;
        std::array<VkFormat, kMaxMrtAttachments> color_formats{};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        bool load_color = true;
        bool load_depth = true;
        bool operator==(const RenderPassKey&) const = default;
    };

    struct PipelineKey {
        u64 vs_hash = 0;
        u64 fs_hash = 0;
        u32 num_colors = 0;
        std::array<VkFormat, kMaxMrtAttachments> color_formats{};
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        DrawPrimitive topology = DrawPrimitive::Triangles;
        bool primitive_restart = false;
        u32 attrib_count = 0;
        std::array<VertexAttribStatePod, kMaxVertexAttribs> attribs{};
        u32 stream_count = 0;
        std::array<VertexStreamStatePod, kMaxVertexStreams> streams{};
        std::array<BlendStatePod, kMaxMrtAttachments> blend{}; // one per color target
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
    /// The tick counts as unfinished from here until its batch is in flight or the replay gives up.
    u64 BeginTick();
    void AddInFlight(QueueEntry& queue, SubmittedBatch batch);
    void AbandonTick() noexcept;
    /// Notes finished submissions without freeing what they hold, so any thread may call it.
    void NoteCompletions();
    /// False when a submission up to target_tick is still unfinished after timeout_ns.
    bool WaitForTick(u32 queue_id, u64 target_tick, u64 timeout_ns);
    void PollQueueCompletions(QueueEntry& queue);
    void WaitQueueTick(QueueEntry& queue, u64 target_tick);
    void ReclaimDeferredResources(u64 completed_tick);
    void ReleaseFinalizedTextures();
    /// Does what TextureInitialize and TexturePoolRegisterTexture left to the replay.
    void ApplyTextureChanges();
    void EnsureImage(TextureEntry& tex);
    void ReleaseTexture(TextureEntry& tex);
    void InitSharedLayouts();
    OwnedCommandBuffer AllocateCommandBuffer();
    vk::DescriptorPool CreateDescriptorPoolChunk();
    vk::DescriptorSets AllocateDescriptorSet(VkDescriptorSetLayout dsl = VK_NULL_HANDLE);
    /// `retired_tick` is the last submission that may use the old layouts.
    void RebuildProgramReflectedLayouts(ProgramEntry& prog, u64 retired_tick);
    enum class PoolSync {
        FirstUse, // only what the GPU has never seen
        Changed,  // and what the CPU changed since
        Flushed,  // the same, and all of it where the GPU may have written
    };
    void NoteGpuWrite(MemoryPoolEntry& pool, u64 offset, u64 size);
    void SyncPool(MemoryPoolEntry& pool, u64 offset, u64 size, PoolSync mode,
                         const GuestMemoryView& mem);
    vk::Buffer CreatePoolBuffer(const MemoryPoolEntry& pool, Vulkan::MemoryUsage usage) const;
    /// False when the range is not read back yet and may not grow.
    bool InvalidatePool(u64 pool_vaddr, s64 offset, u64 size, bool grow, GuestMemoryView& mem);
    /// Makes [offset, offset + size) part of what is read back and waits for the first copy.
    void EnsureReadBack(MemoryPoolEntry& pool, u64 offset, u64 size);
    static void RecordReadBack(vk::CommandBuffer cmd, const MemoryPoolEntry& pool, u64 begin,
                               u64 end);
    static void NoteCpuCopy(MemoryPoolEntry& pool, u64 offset, u64 size,
                            const GuestMemoryView& mem);
    /// Translates every stage of `prog`. `live` is null when nothing is bound yet.
    bool TranslateProgram(ProgramEntry& prog, std::span<const ShaderDataGuest> stages,
                          const GuestMemoryView& mem, const LiveBindings* live);
    void SubmitGraphicsQueue(const VkSubmitInfo& submit_info, VkFence fence);
    VkRenderPass GetOrCreateRenderPass(const RenderPassKey& key);
    VkPipeline GetOrCreateGraphicsPipeline(const PipelineKey& key, const ProgramEntry& prog,
                                           VkRenderPass render_pass, VkPipelineLayout layout);
    VkPipeline GetOrCreateComputePipeline(const ProgramEntry& prog, VkPipelineLayout layout);
    void TransitionTextureLayout(vk::CommandBuffer cmdbuf, TextureEntry& tex,
                                 VkImageLayout new_layout);

    /// Vulkan view of a texture as the guest's NVNtextureView describes it, cached on the texture.
    /// `shader_type` is the type a shader declares: Vulkan wants an array view for an array.
    VkImageView GetTextureView(TextureEntry& tex, const TextureViewPod& view, ViewUse use,
                               std::optional<Shader::TextureType> shader_type = std::nullopt);

    static VkFormat ToVkFormat(Format fmt);
    /// Records the copy of a packaged texture's tiled pool memory into its image.
    void UploadPackagedTexture(vk::CommandBuffer& cmd, TextureEntry& tex, GuestMemoryView& mem,
                               std::vector<vk::Buffer>& transient_buffers);
    /// Records the copy of a linear texture's rows in pool memory into its image.
    void UploadLinearTexture(vk::CommandBuffer& cmd, TextureEntry& tex, GuestMemoryView& mem,
                             std::vector<vk::Buffer>& transient_buffers);

    struct FormatBlock {
        u32 width = 1;
        u32 height = 1;
        u32 bytes = 4;
    };
    static FormatBlock GetFormatBlock(Format fmt);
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
    vk::DescriptorPool m_descriptor_pool;
    vk::DescriptorSetLayout m_descriptor_set_layout;
    vk::PipelineLayout m_pipeline_layout;
    vk::PipelineCache m_pipeline_cache;
    /// Games initialize thousands of samplers from a few settings, and devices limit how many exist.
    std::vector<std::pair<SamplerBuilderPod, vk::Sampler>> m_sampler_cache;
    std::unordered_map<u64, std::weak_ptr<const std::vector<u32>>> m_spirv;
    std::atomic<std::chrono::steady_clock::time_point> m_present_time{};
    std::chrono::steady_clock::time_point m_next_vsync{};
    vk::Buffer m_dummy_ubo;
    vk::Image m_dummy_image;
    vk::ImageView m_dummy_image_view;
    vk::Sampler m_dummy_sampler;

    std::atomic<u32> m_next_generation = 1;
    NvnBufferAddress m_next_gpu_va = 0x1'0000'0000ULL;
    std::atomic<u64> m_next_command_handle = 1;
    u64 m_global_submitted_tick = 0;

    /// Games make thousands of objects per frame, on all threads. Entries never move, so looking one
    /// up takes no lock. As in NVN, one thread at a time may make or finalize a given object.
    template <typename T>
    class ObjectTable {
    public:
        u32 size() const noexcept {
            return m_size.load(std::memory_order_acquire);
        }
        T& operator[](std::size_t index) noexcept {
            return m_chunks[index / kChunk][index % kChunk];
        }
        const T& operator[](std::size_t index) const noexcept {
            return m_chunks[index / kChunk][index % kChunk];
        }
        /// The id of the new entry, or 0 when the table is full.
        u32 Add(T entry) {
            std::scoped_lock lock{m_mutex};
            u32 id = 0;
            if (!m_free.empty()) {
                id = m_free.back();
                m_free.pop_back();
            } else {
                id = m_size.load(std::memory_order_relaxed) + 1;
                if (id > kChunk * kChunks) {
                    return 0;
                }
                if (auto& chunk = m_chunks[(id - 1) / kChunk]; !chunk) {
                    chunk = std::make_unique<T[]>(kChunk);
                }
            }
            (*this)[id - 1] = std::move(entry);
            if (id > m_size.load(std::memory_order_relaxed)) {
                m_size.store(id, std::memory_order_release);
            }
            return id;
        }
        /// False when that object is gone already.
        bool Remove(u32 id, u32 generation) {
            std::scoped_lock lock{m_mutex};
            auto& entry = (*this)[id - 1];
            if (!entry.alive || entry.generation != generation) {
                return false;
            }
            entry.alive = false;
            m_free.push_back(id);
            return true;
        }

    private:
        static constexpr u32 kChunk = 1024;
        static constexpr u32 kChunks = 4096;
        std::array<std::unique_ptr<T[]>, kChunks> m_chunks;
        std::atomic<u32> m_size{0};
        std::vector<u32> m_free;
        std::mutex m_mutex; // to add and remove
    };
    std::vector<DeviceEntry> m_devices;
    std::vector<QueueEntry> m_queues;
    std::vector<MemoryPoolEntry> m_pools;
    /// Flushes and invalidates hold it shared, to add or remove a pool hold it alone. Taken after
    /// m_mutex, never before.
    mutable std::shared_mutex m_pools_mutex;
    /// Guards the contents of a pool, which a flush may change during a replay. Taken after
    /// m_pools_mutex, one at a time. Only a replay makes or reads vk_buffer without it.
    std::array<std::mutex, 64> m_pool_contents;
    std::mutex& ContentsLock(const MemoryPoolEntry& pool) {
        return m_pool_contents[static_cast<std::size_t>(&pool - m_pools.data()) %
                               m_pool_contents.size()];
    }
    /// Guards the ticks and the queues' in_flight and completed_tick. Taken last.
    mutable std::mutex m_flight_mutex;
    u64 m_recording_tick = 0;
    std::map<NvnBufferAddress, u32> m_pool_intervals; // gpu_base -> 1-based pool_id
    ObjectTable<BufferEntry> m_buffers;
    ObjectTable<TextureEntry> m_textures;
    std::vector<SamplerEntry> m_samplers;
    std::vector<TexturePoolEntry> m_texture_pools;
    std::vector<SamplerPoolEntry> m_sampler_pools;
    std::vector<ProgramEntry> m_programs;
    ObjectTable<CommandBufferEntry> m_cmd_buffers;
    /// One for several command buffers: a game that records one on two threads must not break us.
    /// Taken before m_lists_mutex.
    mutable std::array<std::mutex, 64> m_recording;
    /// The game may end a recording while a replay runs, so a replay keeps the lists it is in.
    std::shared_ptr<const RecordedCommandList> FindList(NvnCommandHandle handle) const;
    /// Lists that call it do not replay it any more. Needs m_lists_mutex; let go of the result
    /// without it, as freeing a list takes long.
    std::shared_ptr<const RecordedCommandList> DropList(NvnCommandHandle handle);
    mutable std::mutex m_lists_mutex; // for m_recorded_lists, taken last
    std::unordered_map<NvnCommandHandle, std::shared_ptr<const RecordedCommandList>> m_recorded_lists;
    std::multimap<std::pair<u32, u64>, ListMemory> m_list_memory; // (pool id, start) -> list
    std::atomic<u64> m_next_chunk_serial = 1;
    std::vector<SyncEntry> m_syncs;
    std::vector<EventEntry> m_events;
    std::set<u64> m_cpu_event_storage; // guest addresses nvnEventSignal has written

    /// A submission, or a fence behind one, held until the guest CPU signals an event it waits for.
    struct HeldWork {
        u64 queue_vaddr = 0;
        std::vector<NvnCommandHandle> handles;
        u64 sync_vaddr = 0;   // a fence when set
        u64 window_vaddr = 0; // a present when set
        s32 texture_index = 0;
        u64 checked_signals = 0; // m_cpu_signals when `waits` was found out
        bool waits = false;
    };
    /// Everything the queues must do, in order. m_work_mutex guards it, the events, the syncs and
    /// the replay's owner. Taken before m_lists_mutex and m_flight_mutex, never while waiting.
    mutable std::mutex m_work_mutex;
    std::condition_variable_any m_work_changed;
    u64 m_cpu_signals = 1;
    u32 m_unfinished_presents = 0;
    u64 m_queued_presents = 0; // ever
    std::thread::id m_replay_owner{}; // may replay, and change what a replay uses
    std::unique_ptr<GuestMemoryView> m_replay_memory;
    void ReplayLoop(std::stop_token stop);
    /// True when the next work waits for the guest CPU. Only for the owner, or without one.
    bool FrontWaitsForCpu(const GuestMemoryView& mem);
    bool IsReplayIdle(const GuestMemoryView& mem) {
        return m_replay_owner == std::thread::id{} && (m_held_work.empty() || FrontWaitsForCpu(mem));
    }
    void AddWork(HeldWork work, bool force, GuestMemoryView& mem);
    void ExecutePresent(u64 queue_vaddr, u64 window_vaddr, s32 texture_index, GuestMemoryView& mem);
    /// Most pools only hold textures and code, so a pool gets its buffer when the GPU first uses it.
    void EnsurePoolBuffer(MemoryPoolEntry& pool, const GuestMemoryView& mem);
    std::deque<HeldWork> m_held_work;
    bool WaitsForCpu(std::span<const NvnCommandHandle> handles, const GuestMemoryView& mem) const;
    /// Runs held work up to the next unsignaled event; force also passes those, up to until_sync.
    void RunHeldWork(bool force, GuestMemoryView& mem, u64 until_sync = 0);
    void ExecuteSubmission(u64 queue_vaddr, std::span<const NvnCommandHandle> handles,
                           GuestMemoryView& mem);
    void ExecuteFenceSync(u64 queue_vaddr, u64 sync_vaddr, const GuestMemoryView& mem);
    std::vector<WindowEntry> m_windows;

    std::vector<std::pair<RenderPassKey, vk::RenderPass>> m_render_passes;
    // By vertex and fragment shader: a game has thousands of pipelines, few per program.
    std::map<std::pair<u64, u64>, std::vector<std::pair<PipelineKey, vk::Pipeline>>> m_pipelines;
    std::vector<std::pair<u64, vk::Pipeline>> m_compute_pipelines;
    std::vector<DeferredResource> m_deferred_destruction;
    /// The game makes textures while a replay runs, which finds the changes before its next
    /// submission. Guards the four below. Taken after m_mutex, never while waiting.
    std::mutex m_texture_changes_mutex;
    std::vector<std::pair<u32, u64>> m_finalized_textures; // id, present that releases it
    std::vector<std::pair<u32, u32>> m_new_textures; // id, generation
    std::vector<u32> m_renewed_textures; // ids made again from the same memory
    struct NewSlot {
        u32 pool_id = 0;
        u32 pool_generation = 0;
        std::size_t index = 0;
        TexturePoolEntry::Slot slot{};
    };
    std::vector<NewSlot> m_new_slots;
    /// By id - 1: the generation of a texture the replay may use, or 0. Only for the replay's owner:
    /// a stale id in an old list must not lead to an entry the game is just filling again.
    std::vector<u32> m_live_textures;
    /// The live textures that may share their contents, by pool id and offset. For the same owner.
    std::multimap<std::pair<u32, u64>, u32> m_textures_by_memory;
    TextureEntry* ReplayTexture(u32 id) {
        return id != 0 && id <= m_live_textures.size() && m_live_textures[id - 1] != 0
                   ? &m_textures[id - 1]
                   : nullptr;
    }

    DirectNvnStats m_stats{};
    u64 m_counter = 0; // see CmdWriteMemory
    std::jthread m_replay_thread; // last: it uses everything above
};

} // namespace VideoCore::DirectNvn
