// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <variant>
#include <vector>

#include "common/common_types.h"
#include "video_core/direct_nvn/nvn_types.h"

namespace VideoCore::DirectNvn {

constexpr u32 kMaxColorAttachments = 8;
constexpr u32 kMaxVertexAttribs = 16;
constexpr u32 kMaxVertexStreams = 16;

struct CmdSetRenderTargets {
    u32 num_colors = 0;
    std::array<u32, kMaxColorAttachments> color_texture_ids{};
    std::array<TextureViewPod, kMaxColorAttachments> color_views{};
    u32 depth_texture_id = 0; // 0 = none
    TextureViewPod depth_view{};
};

struct CmdSetViewport {
    s32 x = 0;
    s32 y = 0;
    s32 width = 0;
    s32 height = 0;
};

struct CmdSetScissor {
    s32 x = 0;
    s32 y = 0;
    s32 width = 0;
    s32 height = 0;
};

struct CmdClearColor {
    u32 index = 0;
    std::array<f32, 4> color{};
};

struct CmdClearDepthStencil {
    f32 depth = 1.0f;
    bool depth_mask = true;
    u32 stencil = 0;
    u32 stencil_mask = 0;
};

struct CmdBindProgram {
    u32 program_id = 0;
    u32 stage_bits = 0;
};

struct CmdBindVertexAttribState {
    u32 count = 0;
    std::array<VertexAttribStatePod, kMaxVertexAttribs> attribs{};
};

struct CmdBindVertexStreamState {
    u32 count = 0;
    std::array<VertexStreamStatePod, kMaxVertexStreams> streams{};
};

struct CmdBindVertexBuffer {
    u32 index = 0;
    NvnBufferAddress address = 0;
    u64 size = 0;
};

struct CmdBindUniformBuffer {
    ShaderStage stage = ShaderStage::Vertex;
    u32 index = 0;
    NvnBufferAddress address = 0;
    u64 size = 0;
};

struct CmdBindStorageBuffer {
    ShaderStage stage = ShaderStage::Compute;
    u32 index = 0;
    NvnBufferAddress address = 0;
    u64 size = 0;
};

struct CmdBindTexture {
    ShaderStage stage = ShaderStage::Fragment;
    u32 index = 0;
    u32 texture_id = 0;
    u32 sampler_id = 0;
    bool use_packed_handle = false;
    NvnTextureHandle packed_handle = 0;
};

struct CmdBindSeparateTexture {
    ShaderStage stage = ShaderStage::Fragment;
    u32 index = 0;
    NvnTextureHandle handle = 0;
};

struct CmdBindSeparateSampler {
    ShaderStage stage = ShaderStage::Fragment;
    u32 index = 0;
    NvnTextureHandle handle = 0;
};

struct CmdSetTexturePool {
    u32 pool_id = 0;
};

struct CmdSetSamplerPool {
    u32 pool_id = 0;
};

struct CmdBindBlendState {
    BlendStatePod state{};
};

struct CmdBindColorState {
    ColorStatePod state{};
};

struct CmdBindChannelMaskState {
    ChannelMaskStatePod state{};
};

struct CmdBindMultisampleState {
    MultisampleStatePod state{};
};

struct CmdBindDepthStencilState {
    DepthStencilStatePod state{};
};

struct CmdBindPolygonState {
    PolygonStatePod state{};
};

struct CmdUpdateUniformBuffer {
    NvnBufferAddress dst_address = 0;
    std::vector<u8> data;
};

struct CmdDrawArrays {
    DrawPrimitive mode = DrawPrimitive::Triangles;
    s32 first = 0;
    s32 count = 0;
    s32 base_instance = 0;
    s32 instance_count = 1;
};

struct CmdDrawMeshTasks {
    u32 first = 0;
    u32 count = 0;
    NvnBufferAddress indirect = 0; // when set, the count comes from this address
};

struct CmdDrawElements {
    DrawPrimitive mode = DrawPrimitive::Triangles;
    IndexType index_type = IndexType::UnsignedShort;
    s32 count = 0;
    NvnBufferAddress index_buffer = 0;
    s32 base_vertex = 0;
    s32 base_instance = 0;
    s32 instance_count = 1;
    NvnBufferAddress indirect = 0; // when set, the counts come from this address
};

struct CmdCopyBufferToTexture {
    NvnBufferAddress src_address = 0;
    u32 dst_texture_id = 0;
    CopyRegion region{};
    TextureViewPod dst_view{};
};

struct CmdCopyBufferToBuffer {
    NvnBufferAddress src_address = 0;
    NvnBufferAddress dst_address = 0;
    u64 size = 0;
};

struct CmdCopyTextureToTexture {
    u32 src_texture_id = 0;
    u32 dst_texture_id = 0;
    u32 src_mip = 0;
    u32 dst_mip = 0;
    u32 src_layer = 0;
    u32 dst_layer = 0;
    CopyRegion src_region{};
    CopyRegion dst_region{};
    u32 flags = 0;
};

struct CmdBarrier {
    u32 flags = 0;
};

struct CmdDispatchCompute {
    u32 groups_x = 1;
    u32 groups_y = 1;
    u32 groups_z = 1;
    NvnBufferAddress indirect = 0; // when set, the group counts come from this address
};

/// A control section counts push constants in 32-bit words with one byte.
constexpr u32 kMaxPushConstantBytes = 255 * 4;

struct CmdPushComputeConstants {
    u32 offset = 0;
    std::vector<u8> data;
};

struct RecordedCommandList;

/// Replay refuses deeper calls. It also bounds how deep freeing a list can recurse.
constexpr u32 kMaxCallDepth = 8;

struct CmdCallCommands {
    std::vector<NvnCommandHandle> handles;
    /// The list of each handle, filled in when the calling list ends. Null when there was none.
    std::vector<std::shared_ptr<const RecordedCommandList>> lists;
};

struct CmdBindImage {
    ShaderStage stage = ShaderStage::Compute;
    u32 index = 0;
    NvnTextureHandle handle = 0;
};

struct CmdClearBuffer {
    NvnBufferAddress address = 0;
    u64 size = 0;
    u32 value = 0;
};

struct CmdClearTexture {
    u32 texture_id = 0;
    TextureViewPod view{};
    std::array<f32, 4> color{};
};

struct CmdCopyTextureToBuffer {
    u32 src_texture_id = 0;
    TextureViewPod src_view{};
    CopyRegion region{};
    NvnBufferAddress dst_address = 0;
};

/// Counter reports, value reports and event signals: a small write the guest CPU polls.
struct CmdWriteMemory {
    NvnBufferAddress address = 0; // GPU address, or 0 to use guest_vaddr
    u64 guest_vaddr = 0;
    u32 value = 0;
    bool is_counter = false; // {u64 value, u64 timestamp}
    bool is_timestamp = false; // the counter value stays 0, only the time counts
};

/// The GPU stops here until the event's value satisfies the wait.
struct CmdWaitEvent {
    u64 guest_vaddr = 0;
    u32 value = 0;
    bool at_least = false; // compare as a wrapping >=, not ==
};

struct CmdSetBlendColor {
    std::array<f32, 4> color{};
};

struct CmdSetDepthRange {
    f32 near_z = 0.0f;
    f32 far_z = 1.0f;
};

struct CmdSetRenderEnable {
    bool enable = true;
};

/// Draws and clears only run if the u64 at the address equals (or differs from) the one 16 bytes on.
struct CmdSetRenderEnableConditional {
    NvnBufferAddress address = 0;
    bool if_equal = false;
};

struct CmdSetRasterizerDiscard {
    bool enable = false;
};

struct CmdSetPrimitiveRestart {
    bool enable = false;
};

using CommandToken = std::variant<
    CmdSetRenderTargets,
    CmdSetViewport,
    CmdSetScissor,
    CmdClearColor,
    CmdClearDepthStencil,
    CmdBindProgram,
    CmdBindVertexAttribState,
    CmdBindVertexStreamState,
    CmdBindVertexBuffer,
    CmdBindUniformBuffer,
    CmdBindStorageBuffer,
    CmdBindTexture,
    CmdBindSeparateTexture,
    CmdBindSeparateSampler,
    CmdSetTexturePool,
    CmdSetSamplerPool,
    CmdBindBlendState,
    CmdBindColorState,
    CmdBindChannelMaskState,
    CmdBindMultisampleState,
    CmdBindDepthStencilState,
    CmdBindPolygonState,
    CmdUpdateUniformBuffer,
    CmdDrawArrays,
    CmdDrawMeshTasks,
    CmdDrawElements,
    CmdCopyBufferToTexture,
    CmdCopyBufferToBuffer,
    CmdCopyTextureToTexture,
    CmdBarrier,
    CmdDispatchCompute,
    CmdPushComputeConstants,
    CmdCallCommands,
    CmdBindImage,
    CmdClearBuffer,
    CmdClearTexture,
    CmdCopyTextureToBuffer,
    CmdWriteMemory,
    CmdWaitEvent,
    CmdSetBlendColor,
    CmdSetDepthRange,
    CmdSetRenderEnable,
    CmdSetRenderEnableConditional,
    CmdSetRasterizerDiscard,
    CmdSetPrimitiveRestart>;

struct RecordedCommandList {
    std::vector<CommandToken> tokens;
    /// Whether it, or a list it calls, writes memory or waits for an event.
    bool has_events = false;
    /// How many levels of lists it calls.
    u32 call_depth = 0;
    /// The game freed it or recorded over it, while a list that calls it may still be there.
    mutable std::atomic<bool> dropped = false;
};

} // namespace VideoCore::DirectNvn
